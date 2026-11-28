#pragma once

// The fields of the game's actors that several modules read, one reader each: a character's components, mesh, player
// slot and tags, an actor's root component, a component's owner, a controller's camera manager and leader. Also a user
// widget's tree and a named child found in it by the game's own search. Each is one guarded read or call (null for a
// null object or a fault); any thread may call the reads, the child search only the game thread, and what they return
// belongs to the thread that owns the object.

#include "engine_facts.h"
#include "platform/game_array.h"
#include "platform/guarded.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace lss::players::actor_fields {

/// A character's battle component, or null.
inline std::uint8_t* BattleComponent(const void* character) noexcept
{
    return static_cast<std::uint8_t*>(platform::ReadPointer(character, facts::kCharacterBattleComponent));
}

/// The ability a character's battle component runs now (its FName bits), or 0 for none, no component or a fault.
inline std::uint64_t RunningAbility(const void* character) noexcept
{
    std::uint64_t name = 0;
    const auto*   comp = BattleComponent(character);
    return comp != nullptr && platform::Read(comp + facts::kBattleCompRunningAbility, name) ? name : 0;
}

/// A character's ATB (raw units, a bar is 1000) by its battle component's stats getter; none with no component or a
/// fault. Game thread (a call into the game).
inline std::optional<float> BattleAtb(const void* character) noexcept
{
    using AtbFn       = float (*)(void* stats);
    const auto* comp  = BattleComponent(character);
    void* const stats = comp != nullptr ? platform::ReadPointer(comp, facts::kBattleCompStats) : nullptr;
    const auto* vt    = stats != nullptr ? static_cast<void* const*>(platform::ReadPointer(stats, 0)) : nullptr;
    void*       fn    = nullptr;
    float       atb   = 0.0f;
    if (vt == nullptr || !platform::Read(vt + facts::kStatsAtbSlot, fn) || fn == nullptr ||
        !platform::CallGuarded(reinterpret_cast<AtbFn>(fn), atb, stats))
    {
        return std::nullopt;
    }
    return atb;
}

/// The cancel classes the running ability's opened windows hold now (the first 64, far more than one animation opens).
struct OpenClasses
{
    std::array<std::uint8_t, 64> classes{};
    std::size_t                  count = 0;

    std::span<const std::uint8_t> Held() const noexcept { return std::span(classes).first(count); }
};

/// The running ability's open cancel classes; none with no component, no window open or a fault.
inline std::optional<OpenClasses> OpenCancels(const void* character) noexcept
{
    platform::GameArray open;
    const auto*         comp = BattleComponent(character);
    if (comp == nullptr || !platform::Read(comp + facts::kBattleCompOpenCancels, open) || open.data == nullptr || open.num <= 0)
    {
        return std::nullopt;
    }
    OpenClasses read;
    read.count = std::min(static_cast<std::size_t>(open.num), read.classes.size());
    if (!platform::CopyGuarded(read.classes.data(), open.data, read.count))
    {
        return std::nullopt;
    }
    return read;
}

/// The first of `wanted` (in its order) that the running ability's opened cancel windows hold now; none with no
/// component, no window open or a fault.
inline std::optional<std::uint8_t> OpenCancelHeld(const void* character, std::span<const std::uint8_t> wanted) noexcept
{
    const auto open = OpenCancels(character);
    if (!open)
    {
        return std::nullopt;
    }
    const auto held = open->Held();
    for (const std::uint8_t cls : wanted)
    {
        if (std::find(held.begin(), held.end(), cls) != held.end())
        {
            return cls;
        }
    }
    return std::nullopt;
}

/// A character's field action component, or null.
inline std::uint8_t* FieldAction(const void* character) noexcept
{
    return static_cast<std::uint8_t*>(platform::ReadPointer(character, facts::kCharacterFieldAction));
}

/// A character's battle AI controller, or null.
inline void* BattleAi(const void* character) noexcept
{
    return platform::ReadPointer(character, facts::kCharacterBattleAI);
}

/// A character's skeletal mesh component, or null.
inline std::uint8_t* Mesh(const void* character) noexcept
{
    return static_cast<std::uint8_t*>(platform::ReadPointer(character, facts::kCharacterMesh));
}

/// The player slot a character is held by, or null while its AI runs it.
inline void* PlayerSlot(const void* character) noexcept
{
    return platform::ReadPointer(character, facts::kCharacterPlayerSlot);
}

/// An actor's tag array's data (FName entries), or null.
inline std::uint8_t* Tags(const void* actor) noexcept
{
    return static_cast<std::uint8_t*>(platform::ReadPointer(actor, facts::kActorTags));
}

/// An actor's root component, or null.
inline std::uint8_t* RootComponent(const void* actor) noexcept
{
    return static_cast<std::uint8_t*>(platform::ReadPointer(actor, facts::kActorRootComponent));
}

/// The actor that owns a component, or null.
inline void* ComponentOwner(const void* component) noexcept
{
    return platform::ReadPointer(component, facts::kComponentOwner);
}

/// The field action component a field action state belongs to, or null.
inline void* ActionStateComponent(const void* state) noexcept
{
    return platform::ReadPointer(state, facts::kStateComponent);
}

/// A player controller's camera manager, or null.
inline void* CameraManager(const void* controller) noexcept
{
    return platform::ReadPointer(controller, facts::kControllerCameraManager);
}

/// The character a controller leads with, or null.
inline void* LeaderCharacter(const void* controller) noexcept
{
    return platform::ReadPointer(controller, facts::kControllerLeaderCharacter);
}

/// A user widget's widget tree (its named children are found in it), or null.
inline void* WidgetTree(const void* userWidget) noexcept
{
    return platform::ReadPointer(userWidget, facts::kUserWidgetTree);
}

/// A user widget's named child, found by the game's own tree search with the name the game's name global holds, or null
/// (no widget, no tree, a faulting read or call, or no such child).
inline void* ChildByName(const void* userWidget, const std::uint64_t* nameGlobal, facts::WidgetTreeFindFn find) noexcept
{
    void* const   tree  = userWidget != nullptr ? WidgetTree(userWidget) : nullptr;
    std::uint64_t name  = 0;
    void*         child = nullptr;
    if (tree == nullptr || find == nullptr || nameGlobal == nullptr || !platform::CopyGuarded(&name, nameGlobal, sizeof(name)) ||
        !platform::CallGuarded(find, child, tree, static_cast<const void*>(&name)))
    {
        return nullptr;
    }
    return child;
}

}  // namespace lss::players::actor_fields
