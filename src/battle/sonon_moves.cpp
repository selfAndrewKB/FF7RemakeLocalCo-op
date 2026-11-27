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
#include <string>
#include <string_view>

namespace lss::battle::sonon_moves {

namespace {

using platform::GameArray;
using platform::Read;

using FindRowFn = std::uint8_t* (*)(const void* tables, std::uint64_t name);
using AllocFn   = void* (*)(std::uint64_t size, std::uint32_t alignment);
using FreeFn    = void (*)(void* block);

constexpr std::size_t kStaffs      = facts::kSononWeapons.size();
constexpr std::size_t kTriangles   = facts::kSononTriangleMoves.size();
constexpr std::size_t kNamePrefix  = std::wstring_view(L"PC0006_00_").size();  // the console's words drop it
constexpr unsigned    kRefindTicks = 60;  // rows that are in are looked up again this often (another table may cover them)

bool         g_installed = false;
FindRowFn    g_findRow   = nullptr;
AllocFn      g_alloc     = nullptr;
FreeFn       g_free      = nullptr;
void* const* g_tables    = nullptr;  // the Equipment rows' three slots

// The console's settings (any thread); the rows follow them on the game thread.
std::atomic<bool>        g_on{true};
std::atomic<std::size_t> g_triangle{0};  // index into facts::kSononTriangleMoves

/// One staff's row: where the mod's values are in (null: the game's own) and the table slot it lives in, what the game
/// had there, the mod's one-entry Triangle list (a block of the game's allocator; while the row is in, the row owns it),
/// and a row the mod could not put its values in (logged once, tried again only at another row).
struct Staff
{
    std::uint64_t  name   = 0;
    std::uint8_t*  row    = nullptr;
    std::size_t    slot   = 0;
    void*          table  = nullptr;
    std::uint64_t  normal = 0, aerial = 0;
    std::uint8_t   type   = 0;
    GameArray      unique;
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
std::array<Staff, kStaffs>            g_staffs;
std::uint64_t                         g_groundName = 0, g_aerialName = 0;
std::array<std::uint64_t, kTriangles> g_triangleNames{};
bool                                  g_in        = false;  // at least one row holds the mod's values
std::uint64_t                         g_lastMove  = 0;      // Sonon's running ability last logged while the rows are in
bool                                  g_namesSaid = false;  // a missing name was logged
unsigned                              g_ticks     = 0;

/// The names the rows need now (the chains, the staffs, the chosen Triangle move), found; false while the engine lacks
/// one. Logged when one is missing, and again once all are there.
bool NamesKnown(std::size_t choice) noexcept
{
    bool known = platform::FindNameOnce(g_groundName, facts::kSononGroundChain) != 0;
    known      = platform::FindNameOnce(g_aerialName, facts::kSononAerialChain) != 0 && known;
    known      = platform::FindNameOnce(g_triangleNames[choice], facts::kSononTriangleMoves[choice]) != 0 && known;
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
    return known;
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
    return Read(staff.row + facts::kEquipNormalAttack, normal) && normal == g_groundName &&
           Read(staff.row + facts::kEquipAerialAttack, aerial) && aerial == g_aerialName &&
           Read(staff.row + facts::kEquipUniqueAbilities, unique) && unique.data == staff.block;
}

std::wstring Word(std::size_t triangle)
{
    return std::wstring(facts::kSononTriangleMoves[triangle]).substr(kNamePrefix);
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

/// The staff's row with the mod's values: the game's saved first (a row already holding the mod's names is refused,
/// so the mod's values are never kept as the game's), the Triangle's block allocated once.
void PutIn(Staff& staff, const Found& found, std::uint64_t triangle) noexcept
{
    std::uint8_t* const row = found.row;
    if (!Read(row + facts::kEquipNormalAttack, staff.normal) || !Read(row + facts::kEquipAerialAttack, staff.aerial) ||
        !Read(row + facts::kEquipUniqueType, staff.type) || !Read(row + facts::kEquipUniqueAbilities, staff.unique))
    {
        Refuse(staff, row, L"unreadable");
        return;
    }
    if (staff.normal == g_groundName || staff.aerial == g_aerialName)
    {
        Refuse(staff, row, L"it already carries the mod's combos, not the game's");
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
    if (!platform::WriteGuarded(staff.block, &triangle, sizeof(triangle)) ||
        !platform::WriteGuarded(row + facts::kEquipUniqueAbilities, &list, sizeof(list)) ||
        !platform::WriteGuarded(row + facts::kEquipUniqueType, &type, sizeof(type)) ||
        !platform::WriteGuarded(row + facts::kEquipNormalAttack, &g_groundName, sizeof(g_groundName)) ||
        !platform::WriteGuarded(row + facts::kEquipAerialAttack, &g_aerialName, sizeof(g_aerialName)))
    {
        WriteSaved(row, staff);
        Refuse(staff, row, L"a write was refused; put back as the game had it");
        return;
    }
    staff.row   = row;
    staff.slot  = found.slot;
    staff.table = found.table;
    platform::LogDebug(L"sonon moves: {} in (ground {} and aerial {} were the game's, its Triangle list {} entries)",
                       platform::NameOrBits(staff.name), platform::NameOrBits(staff.normal), platform::NameOrBits(staff.aerial),
                       staff.unique.num);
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

/// Each staff's row in, kept in, or followed to another table; the Triangle's entry follows the console's choice.
void KeepIn() noexcept
{
    const std::size_t choice = g_triangle.load(std::memory_order_relaxed);
    if (!NamesKnown(choice))
    {
        return;
    }
    const std::uint64_t triangle = g_triangleNames[choice];
    const bool          refind   = g_ticks++ % kRefindTicks == 0;
    bool                anyIn    = false;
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
                    PutIn(staff, found, triangle);
                }
            }
        }
        std::uint64_t entry = 0;
        if (staff.row != nullptr && Read(staff.block, entry) && entry != triangle)
        {
            platform::WriteGuarded(staff.block, &triangle, sizeof(triangle));
        }
        anyIn = anyIn || staff.row != nullptr;
    }
    if (anyIn && !g_in)
    {
        platform::Log(L"sonon moves: a player holds Sonon: his staffs' ground combo is {} (and its next steps), aerial {} (and its "
                      L"next steps), Triangle {}",
                      facts::kSononGroundChain, facts::kSononAerialChain, facts::kSononTriangleMoves[choice]);
    }
    g_in = anyIn;
}

/// While the rows are in: each move Sonon starts, for the log (the chains and the Triangle as the game plays them).
void LogMove(void* sonon) noexcept
{
    const std::uint64_t move = players::actor_fields::RunningAbility(sonon);
    if (move != g_lastMove)
    {
        g_lastMove = move;
        if (move != 0)
        {
            platform::LogDebug(L"sonon moves: Sonon starts {}", platform::NameOrBits(move));
        }
    }
}

void RegisterCommands()
{
    control::Register({.name  = L"sonon.moves",
                       .shape = control::Shape::OnOff,
                       .help  = L"a player's Sonon in INTERmission uses his Synergy moves as his combos and a Triangle move (off: "
                                L"his own moves)",
                       .set   = [](const control::Value& v) {
                           const bool on = std::get<bool>(v);
                           g_on          = on;
                           platform::Log(L"sonon moves {}", on ? L"on" : L"off");
                           return control::Outcome{true, on ? L"his Synergy moves while a player holds him" : L"his own moves"};
                       },
                       .get   = [] { return control::Value{g_on.load()}; }});
    control::Entry triangle{.name  = L"sonon.triangle",
                            .shape = control::Shape::Word,
                            .help  = L"the Synergy move a player's Sonon starts with Triangle"};
    for (std::size_t i = 0; i < kTriangles; ++i)
    {
        triangle.words.push_back(Word(i));
    }
    triangle.set = [](const control::Value& v) {
        const auto& word = std::get<std::wstring>(v);
        for (std::size_t i = 0; i < kTriangles; ++i)
        {
            if (Word(i) == word)
            {
                g_triangle = i;
                platform::Log(L"sonon moves: Triangle {}", facts::kSononTriangleMoves[i]);
                return control::Outcome{true, std::format(L"Triangle {}", word)};
            }
        }
        return control::Outcome{false, L"not one of the safe moves"};
    };
    triangle.get = [] { return control::Value{Word(g_triangle.load())}; };
    control::Register(std::move(triangle));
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
    g_findRow   = reinterpret_cast<FindRowFn>(*findRow);
    g_alloc     = reinterpret_cast<AllocFn>(*alloc);
    g_free      = reinterpret_cast<FreeFn>(*release);
    g_tables    = reinterpret_cast<void* const*>(*tables);
    g_installed = true;
    RegisterCommands();
    platform::Log(L"sonon moves: a player's Sonon in INTERmission uses his Synergy moves as his combos and Triangle {}",
                  facts::kSononTriangleMoves[g_triangle.load()]);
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
    KeepIn();
    if (g_in)
    {
        LogMove(sonon);
    }
}

}  // namespace lss::battle::sonon_moves
