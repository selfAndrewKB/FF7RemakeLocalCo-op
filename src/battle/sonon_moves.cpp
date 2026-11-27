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
constexpr std::size_t kChoices     = 4;  // at most this many options per choice
constexpr std::size_t kNamePrefix  = std::wstring_view(L"PC0006_00_").size();  // the console's words drop it
constexpr unsigned    kRefindTicks = 60;  // rows that are in are looked up again this often (another table may cover them)

bool         g_installed = false;
FindRowFn    g_findRow   = nullptr;
AllocFn      g_alloc     = nullptr;
FreeFn       g_free      = nullptr;
void*        g_setStep   = nullptr;  // the component's next-step setter, as its vtable slot must hold it
void* const* g_tables    = nullptr;  // the Equipment rows' three slots

std::atomic<bool> g_on{true};  // the console's (any thread); the rows follow it on the game thread

/// One of the console's choices (the ground combo, the finisher, the aerial combo, the Triangle move): its options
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
Choice g_finisher{L"finisher", facts::kSononFinishers};
Choice g_aerial{L"aerial combo", facts::kSononAerialChains};
Choice g_triangle{L"Triangle", facts::kSononTriangleMoves};
static_assert(facts::kSononGroundChains.size() <= kChoices && facts::kSononFinishers.size() <= kChoices &&
              facts::kSononAerialChains.size() <= kChoices && facts::kSononTriangleMoves.size() <= kChoices);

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
    return true;
}());

/// This tick's picks (each read once from the console's), the mod's values for a row, and the names the finisher
/// follows (0 while it is off: not his own two steps, or no finisher picked). `valid` false: a name is still missing.
struct Wanted
{
    bool          valid = false;
    std::size_t   groundPick = 0, finisherPick = 0, aerialPick = 0, trianglePick = 0;
    std::uint64_t ground = 0, aerial = 0, triangle = 0;
    std::uint64_t ownSecond = 0, finisher = 0;
    std::uint8_t  finisherDigit = 0;
};

std::uint64_t g_ownSecondName = 0;  // game thread

/// One staff's row: where the mod's values are in (null: the game's own) and the table slot it lives in, what the game
/// had there, what the mod wrote, the mod's one-entry Triangle list (a block of the game's allocator; while the row is
/// in, the row owns it), and a row the mod could not put its values in (logged once, tried again only at another row).
struct Staff
{
    std::uint64_t  name    = 0;
    std::uint8_t*  row     = nullptr;
    std::size_t    slot    = 0;
    void*          table   = nullptr;
    std::uint64_t  normal  = 0, aerial = 0;
    std::uint8_t   type    = 0;
    GameArray      unique;
    std::uint64_t  wroteGround = 0, wroteAerial = 0;
    std::uint64_t* block   = nullptr;
    std::uint8_t*  refused = nullptr;
    bool           unfound = false;  // the last lookup found no row: looked up again only every kRefindTicks
};

/// A staff's row as the game's lookup finds it: `read` false when a lookup faulted (nothing is decided on this tick).
struct Found
{
    bool          read  = false;
    std::uint8_t* row   = nullptr;
    std::size_t   slot  = 0;
    void*         table = nullptr;
};

// Game thread.
std::array<Staff, kStaffs> g_staffs;
bool                       g_in        = false;  // at least one row holds the mod's values
std::uint64_t              g_lastMove  = 0;      // Sonon's running ability last followed while the rows are in
std::uint64_t              g_lastFinisher = 0;   // and the finisher it was followed with
bool                       g_namesSaid = false;  // a missing name was logged
unsigned                   g_ticks     = 0;
Wanted                     g_lastWanted;         // the last tick's values with every name known

/// This tick's picks and the names the rows need now (the staffs and the picked options), found; false while the engine
/// lacks one. Logged when one is missing, and again once all are there.
bool NamesKnown(Wanted& wanted) noexcept
{
    wanted.groundPick   = g_ground.Picked();
    wanted.finisherPick = g_finisher.Picked();
    wanted.aerialPick   = g_aerial.Picked();
    wanted.trianglePick = g_triangle.Picked();
    wanted.ground       = g_ground.Name(wanted.groundPick);
    wanted.aerial       = g_aerial.Name(wanted.aerialPick);
    wanted.triangle     = g_triangle.Name(wanted.trianglePick);
    bool known          = wanted.ground != 0 && wanted.aerial != 0 && wanted.triangle != 0;
    // The finisher follows his own two steps only, and only when one is picked.
    if (wanted.groundPick == facts::kSononGroundOwnSteps && wanted.finisherPick != facts::kSononFinisherNone)
    {
        wanted.ownSecond     = platform::FindNameOnce(g_ownSecondName, facts::kSononOwnSecondStep);
        wanted.finisher      = g_finisher.Name(wanted.finisherPick);
        wanted.finisherDigit = StepDigit(g_finisher.options[wanted.finisherPick]);
        known                = wanted.ownSecond != 0 && wanted.finisher != 0 && known;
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

/// A finisher is picked and his own second step is the move running: the finisher comes next.
bool OwnSecondRuns(const Wanted& wanted, std::uint64_t running) noexcept
{
    return wanted.finisher != 0 && running == wanted.ownSecond;
}

/// The table in slot `slot` now (null when empty or unread).
void* TableIn(std::size_t slot) noexcept
{
    void* table = nullptr;
    return Read(g_tables + slot, table) ? table : nullptr;
}

/// The staff's row as the game's weapon lookup finds it: the first slot whose table has it.
Found Lookup(const Staff& staff) noexcept
{
    Found found{.read = true};
    for (std::size_t slot = 0; slot < facts::kTableSlots; ++slot)
    {
        void* const table = TableIn(slot);
        if (table == nullptr)
        {
            continue;
        }
        void*         one[facts::kTableSlots]{};
        std::uint8_t* row = nullptr;
        one[slot]         = table;
        if (!platform::CallGuarded(g_findRow, row, static_cast<const void*>(one), staff.name))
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

/// The row the mod's values are in still lives: its table is still in its slot. A new table at the old address passes
/// this; HoldsMine then tells it apart (no row of the game's points at the mod's block).
bool TableAlive(const Staff& staff) noexcept
{
    return staff.row != nullptr && TableIn(staff.slot) == staff.table;
}

/// The row still holds what the mod wrote.
bool HoldsMine(const Staff& staff) noexcept
{
    std::uint64_t normal = 0, aerial = 0;
    GameArray     unique;
    return Read(staff.row + facts::kEquipNormalAttack, normal) && normal == staff.wroteGround &&
           Read(staff.row + facts::kEquipAerialAttack, aerial) && aerial == staff.wroteAerial &&
           Read(staff.row + facts::kEquipUniqueAbilities, unique) && unique.data == staff.block;
}

/// The game's values written back from the saved bytes.
void WriteSaved(std::uint8_t* row, const Staff& staff) noexcept
{
    platform::WriteGuarded(row + facts::kEquipUniqueAbilities, &staff.unique, sizeof(staff.unique));
    platform::WriteGuarded(row + facts::kEquipUniqueType, &staff.type, sizeof(staff.type));
    platform::WriteGuarded(row + facts::kEquipNormalAttack, &staff.normal, sizeof(staff.normal));
    platform::WriteGuarded(row + facts::kEquipAerialAttack, &staff.aerial, sizeof(staff.aerial));
}

/// The staff's row no longer the mod's to put back: its table left its slot or the game wrote the row. The block goes
/// with the row (the game frees it as its own).
void Abandon(Staff& staff, const wchar_t* why) noexcept
{
    platform::LogWarning(L"sonon moves: {}'s row is the game's again ({}); whatever of the mod's values it still holds stays "
                         L"until the game builds the row anew, and the mod leaves it alone",
                         platform::NameOrBits(staff.name), why);
    staff.refused = staff.row;
    staff.block   = nullptr;
    staff.row     = nullptr;
}

/// The staff's row (its table alive, the mod's values in it) put back from the saved bytes; the block is the mod's again.
void PutBack(Staff& staff) noexcept
{
    WriteSaved(staff.row, staff);
    platform::LogDebug(L"sonon moves: {} back to the game's", platform::NameOrBits(staff.name));
    staff.row = nullptr;
}

/// The staff's row put back where it can be, abandoned where it cannot.
void Release(Staff& staff) noexcept
{
    if (staff.row == nullptr)
    {
        return;
    }
    if (!TableAlive(staff))
    {
        Abandon(staff, L"its table was unloaded");
    }
    else if (!HoldsMine(staff))
    {
        Abandon(staff, L"the game wrote it");
    }
    else
    {
        PutBack(staff);
    }
}

/// A row the mod could not put its values in: logged once, tried again only at another row.
void Refuse(Staff& staff, std::uint8_t* row, const wchar_t* why) noexcept
{
    staff.refused = row;
    platform::LogWarning(L"sonon moves: {}'s row stays the game's ({})", platform::NameOrBits(staff.name), why);
}

/// The staff's row with the mod's values: the game's saved first (a row with a Triangle list is refused: the game gives
/// his staffs none, so it is the mod's, and the mod's values are never kept as the game's), the block allocated once.
void PutIn(Staff& staff, const Found& found, const Wanted& wanted) noexcept
{
    std::uint8_t* const row = found.row;
    if (!Read(row + facts::kEquipNormalAttack, staff.normal) || !Read(row + facts::kEquipAerialAttack, staff.aerial) ||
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
        void* block = nullptr;
        if (!platform::CallGuarded(g_alloc, block, std::uint64_t{sizeof(std::uint64_t)}, std::uint32_t{alignof(std::uint64_t)}) ||
            block == nullptr)
        {
            Refuse(staff, row, L"the game's allocator gave no block for its Triangle");
            return;
        }
        staff.block = static_cast<std::uint64_t*>(block);
    }
    const std::uint8_t type = facts::kUniqueTypeAbility;
    const GameArray    list{staff.block, 1, 1};
    if (!platform::WriteGuarded(staff.block, &wanted.triangle, sizeof(wanted.triangle)) ||
        !platform::WriteGuarded(row + facts::kEquipUniqueAbilities, &list, sizeof(list)) ||
        !platform::WriteGuarded(row + facts::kEquipUniqueType, &type, sizeof(type)) ||
        !platform::WriteGuarded(row + facts::kEquipNormalAttack, &wanted.ground, sizeof(wanted.ground)) ||
        !platform::WriteGuarded(row + facts::kEquipAerialAttack, &wanted.aerial, sizeof(wanted.aerial)))
    {
        WriteSaved(row, staff);
        Refuse(staff, row, L"a write was refused; put back as the game had it");
        return;
    }
    staff.row         = row;
    staff.slot        = found.slot;
    staff.table       = found.table;
    staff.wroteGround = wanted.ground;
    staff.wroteAerial = wanted.aerial;
    platform::LogDebug(L"sonon moves: {} in (ground {} and aerial {} were the game's)", platform::NameOrBits(staff.name),
                       platform::NameOrBits(staff.normal), platform::NameOrBits(staff.aerial));
}

/// A row that is in follows a changed pick (the console's, between ticks).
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
}

void ReleaseAll(const wchar_t* why) noexcept
{
    if (!g_in)
    {
        return;
    }
    for (Staff& staff : g_staffs)
    {
        Release(staff);
    }
    g_in       = false;
    g_lastMove = 0;
    platform::Log(L"sonon moves: his staffs' rows are the game's again ({})", why);
}

/// Each staff's row in, kept in, or followed to another table; the values follow the console's picks, and while his own
/// second step runs (`running`) the first step names the finisher. Answers this tick's values.
Wanted KeepIn(std::uint64_t running) noexcept
{
    Wanted wanted;
    if (NamesKnown(wanted))
    {
        g_lastWanted = wanted;
    }
    else if (g_lastWanted.valid)
    {
        wanted       = g_lastWanted;  // a pick whose name is still missing: the rows keep the last values
        wanted.valid = false;
    }
    else
    {
        return wanted;
    }
    if (OwnSecondRuns(wanted, running))
    {
        wanted.ground = wanted.finisher;
    }
    const bool refind = g_ticks++ % kRefindTicks == 0;
    bool       anyIn  = false;
    for (Staff& staff : g_staffs)
    {
        if (staff.row != nullptr && (!TableAlive(staff) || !HoldsMine(staff)))
        {
            Release(staff);
        }
        if (refind || (staff.row == nullptr && staff.refused == nullptr && !staff.unfound))
        {
            const Found found = Lookup(staff);
            if (found.read)
            {
                staff.unfound = found.row == nullptr;
                if (staff.row != nullptr && found.row != staff.row)
                {
                    PutBack(staff);  // another table covers it now; its table still holds the old row
                }
                if (staff.row == nullptr && found.row != nullptr && found.row != staff.refused)
                {
                    PutIn(staff, found, wanted);
                }
            }
        }
        if (staff.row != nullptr)
        {
            FollowPicks(staff, wanted);
        }
        anyIn = anyIn || staff.row != nullptr;
    }
    if (anyIn && !g_in)
    {
        platform::Log(L"sonon moves: a player holds Sonon: his staffs' ground combo starts {} (finisher {}), aerial {}, Triangle {}",
                      g_ground.options[wanted.groundPick], g_finisher.options[wanted.finisherPick],
                      g_aerial.options[wanted.aerialPick], g_triangle.options[wanted.trianglePick]);
    }
    if (!anyIn)
    {
        g_lastMove = 0;  // the next move is followed afresh once a row is in again
    }
    g_in = anyIn;
    return wanted;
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

/// While the rows are in, at each move Sonon starts (or a finisher picked anew mid-move): the finisher's next step (its
/// digit once his own second step has started; his first step's once the finisher has), and the move for the log.
void FollowMove(void* sonon, std::uint64_t running, const Wanted& wanted) noexcept
{
    if (running == g_lastMove && wanted.finisher == g_lastFinisher)
    {
        return;
    }
    g_lastMove     = running;
    g_lastFinisher = wanted.finisher;
    if (running == 0)
    {
        return;
    }
    const bool toFinisher = OwnSecondRuns(wanted, running);
    const bool finished   = wanted.finisher != 0 && running == wanted.finisher;
    if (!toFinisher && !finished)
    {
        platform::LogDebug(L"sonon moves: Sonon starts {}", platform::NameOrBits(running));
        return;
    }
    const bool set = SetNextStep(sonon, toFinisher ? wanted.finisherDigit : facts::kComboStepFirst);
    platform::LogDebug(L"sonon moves: Sonon starts {}; the next press {} {}", platform::NameOrBits(running),
                       set ? L"starts" : L"(the game's next-step setter is not the checked one, or faulted) would start",
                       toFinisher ? g_finisher.options[wanted.finisherPick] : g_ground.options[wanted.groundPick]);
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

void RegisterCommands()
{
    control::Register({.name  = L"sonon.moves",
                       .shape = control::Shape::OnOff,
                       .help  = L"a player's Sonon in INTERmission uses the picked combos and a Triangle move (off: his own "
                                L"moves)",
                       .set   = [](const control::Value& v) {
                           const bool on = std::get<bool>(v);
                           g_on          = on;
                           platform::Log(L"sonon moves {}", on ? L"on" : L"off");
                           return control::Outcome{true, on ? L"the picked moves while a player holds him" : L"his own moves"};
                       },
                       .get   = [] { return control::Value{g_on.load()}; }});
    RegisterChoice(L"sonon.ground", g_ground, L"the first step of a player's Sonon's ground combo (the game chains the rest)");
    RegisterChoice(L"sonon.finisher", g_finisher,
                   L"the third step after his own two (Atk001: none, his two steps loop); only with sonon.ground Atk001");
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
        platform::LogWarning(L"sonon moves: the battle component's next-step setter is not what the research read; no finisher "
                             L"follows his own two steps");
    }
    g_findRow   = reinterpret_cast<FindRowFn>(*findRow);
    g_alloc     = reinterpret_cast<AllocFn>(*alloc);
    g_free      = reinterpret_cast<FreeFn>(*release);
    g_setStep   = setStep ? reinterpret_cast<void*>(*setStep) : nullptr;
    g_tables    = reinterpret_cast<void* const*>(*tables);
    g_installed = true;
    RegisterCommands();
    platform::Log(L"sonon moves: a player's Sonon in INTERmission: ground combo from {} (finisher {}), aerial from {}, Triangle {}",
                  g_ground.options[0], g_finisher.options[0], g_aerial.options[0], g_triangle.options[0]);
    return true;
}

void Remove() noexcept
{
    ReleaseAll(L"the mod is removed");
    for (Staff& staff : g_staffs)
    {
        if (staff.block != nullptr)
        {
            // Put back above (an abandoned row took its block along): no row points at it, so it is the mod's to free.
            platform::CallGuarded(g_free, static_cast<void*>(staff.block));
            staff.block = nullptr;
        }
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
    const std::uint64_t running = players::actor_fields::RunningAbility(sonon);
    const Wanted        wanted  = KeepIn(running);
    if (g_in && wanted.valid)
    {
        FollowMove(sonon, running, wanted);
    }
}

}  // namespace lss::battle::sonon_moves
