#include "views/main_camera_shape.h"

#define RC_UNREAL_DISABLE_PROPERTY_DEPRECATION_WARNINGS
#include <Unreal/CoreUObject/UObject/UnrealType.hpp>
#include <Unreal/FField.hpp>
#include <Unreal/NameTypes.hpp>
#include <Unreal/UFunction.hpp>
#include <Unreal/UObject.hpp>
#include <Unreal/UObjectGlobals.hpp>

#include "control/registry.h"
#include "engine_facts.h"
#include "platform/guarded.h"
#include "platform/log.h"
#include "players/local_player_list.h"
#include "players/unreal_call.h"
#include "render/movie_frame.h"
#include "views/columns.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>

namespace lss::views::main_camera_shape {

namespace {

using RC::Unreal::UFunction;
using RC::Unreal::UObject;
namespace list = players::local_player_list;

constexpr std::uint32_t kLookUpRetryTicks = 120;  // a test not found yet (a class not loaded) is looked up again then
constexpr std::uint32_t kFrameGraceTicks  = 15;   // ticks without a movie frame drawn before the picture counts as gone (a frame is drawn every tick)

// Game thread.
const void* g_camera  = nullptr;  // the main camera cleared (or found clear) while the views filled
bool        g_cleared = false;    // the mod cleared that camera's constraint (and it is to be set back)
bool        g_warned  = false;    // a failed setter call is retried each tick and logged once
Fill        g_fill    = Fill::None;  // why player 1's camera filled its view at the last tick (an Info line per change)

/// A main camera held to 16:9 for a movie: its component, and for player 1's whether the rule above had
/// cleared it (the record handed back at the moment's end).
struct Hold
{
    const void* component = nullptr;
    bool        playerOne = false;
    bool        cleared   = false;
};
std::array<Hold, columns::kMaxColumns> g_holds{};
bool           g_movieBars  = true;     // the switch
bool           g_moviePlays = false;    // the game's test at the last tick
std::uint32_t  g_framesDrawn = 0;       // the movie frame's count of frames drawn, at the last tick
bool           g_framesSeen  = false;   // frames drawn while this movie's entry plays
std::uint32_t  g_lastFrameAt = 0;       // the tick the count last advanced (or the entry began)
bool           g_pictureGone = false;
int            g_intensityTenths = -1;  // the last drawn intensity logged, in tenths
const wchar_t* g_holding    = nullptr;  // what the views are held for now (null: nothing)
bool           g_holdWarned = false;    // a refused hold or give-back, logged once per moment

// The game's movie test, looked up until found (a wrong shape is final).
UObject*      g_cutApi      = nullptr;
UFunction*    g_isPlaying   = nullptr;
std::int32_t  g_movieParam  = -1;  // the MV parameter's offset in the frame
std::int32_t  g_resultParam = -1;  // the result's
bool          g_wrongShape  = false;
bool          g_missLogged  = false;
std::uint32_t g_ticks       = 0;
std::uint32_t g_lookUpAt    = 0;

/// Logs a setter call's outcome: the change at Info, a failure once at Warning (`warned` latched) until a call succeeds.
template <class... Args>
void Note(bool& warned, bool done, std::wformat_string<Args...> fmt, Args&&... args) noexcept
{
    if (done || !warned)
    {
        platform::LogAt(done ? platform::Level::Info : platform::Level::Warning, fmt, std::forward<Args>(args)...);
    }
    warned = !done;
}

/// A one-byte parameter's offset in `function`'s frame, or -1.
std::int32_t ByteParameter(UFunction* function, const wchar_t* name) noexcept
try
{
    auto* parameter = function->FindProperty(RC::Unreal::FName(name, RC::Unreal::FNAME_Find));
    if (parameter == nullptr || parameter->GetSize() != 1 || parameter->GetOffset_Internal() < 0 ||
        parameter->GetOffset_Internal() >= function->GetParmsSize())
    {
        return -1;
    }
    return parameter->GetOffset_Internal();
}
catch (...)
{
    return -1;
}

bool LookUpMovieTest() noexcept
try
{
    if (g_isPlaying != nullptr || g_wrongShape || g_ticks < g_lookUpAt)
    {
        return g_isPlaying != nullptr;
    }
    g_lookUpAt     = g_ticks + kLookUpRetryTicks;
    auto* function = RC::Unreal::UObjectGlobals::StaticFindObject<UFunction*>(nullptr, nullptr, facts::kCutsceneIsPlayingTypePath);
    g_cutApi       = players::ClassDefaultOf(facts::kEndCutApiClassPath);
    if (function == nullptr || g_cutApi == nullptr)
    {
        if (!g_missLogged)
        {
            g_missLogged = true;
            platform::Log(L"camera shape: EndCutAPI.IsPlaying_TypeSpecify not found yet; looked up again every {} ticks",
                          kLookUpRetryTicks);
        }
        return false;
    }
    g_movieParam  = function->GetParmsSize() <= 8 ? ByteParameter(function, STR("MV")) : -1;
    g_resultParam = function->GetParmsSize() <= 8 ? ByteParameter(function, STR("ReturnValue")) : -1;
    if (g_movieParam < 0 || g_resultParam < 0)
    {
        g_wrongShape = true;
        platform::LogWarning(L"camera shape: EndCutAPI.IsPlaying_TypeSpecify is not the function the mod expects; a movie keeps "
                             L"each view's shape (cut on a view of another shape than 16:9)");
        return false;
    }
    g_isPlaying = function;
    return true;
}
catch (...)
{
    g_isPlaying = nullptr;
    return false;
}

/// The game's own answer: whether a pre-rendered movie plays now; nullopt while the test is unavailable or raised.
std::optional<bool> MoviePlays() noexcept
{
    if (!LookUpMovieTest())
    {
        return std::nullopt;
    }
    alignas(8) std::uint8_t frame[8]{};
    frame[g_movieParam] = 1;  // MV alone
    if (!players::GuardedProcessEvent(g_cutApi, g_isPlaying, frame))
    {
        return std::nullopt;
    }
    return frame[g_resultParam] != 0;
}

/// Player 1's main camera: filled while two or more views fill the window or a real-time scene shows in one window,
/// held to 16:9 again at any other one view. `held`: the movie's hold owns this camera now (it is left to that rule
/// until the movie ends).
void TickPlayerOne(UObject* manager, const MainCamera& camera, Fill fill, bool held) noexcept
{
    if (fill != Fill::None)
    {
        if (camera.component == g_camera || held)
        {
            return;
        }
        // A new main camera: its own value is the one to respect; a failed clear leaves it unrecorded, tried again.
        g_cleared = false;
        if (camera.constrained && !list::FillView(manager))
        {
            Note(g_warned, false, L"main camera: player 1's could not be set to fill its view; its view keeps the game's 16:9 "
                                  L"bars (tried again each tick)");
            return;
        }
        g_cleared = camera.constrained;
        g_camera  = camera.component;
        if (g_cleared)
        {
            Note(g_warned, true, L"main camera: player 1's fills its view (the game's SetConstraintAspectRatio(false)); {}",
                 fill == Fill::Scene ? L"a real-time scene shows at the window's width" : L"two or more views fill the window");
        }
        return;
    }
    if (g_cleared && camera.component == g_camera && !camera.constrained)
    {
        if (!list::HoldView(manager, true))
        {
            Note(g_warned, false, L"main camera: player 1's could not be held to 16:9 again; a window of another shape shows its "
                                  L"picture stretched (tried again each tick)");
            return;
        }
        Note(g_warned, true, L"main camera: player 1's holds its picture to 16:9 again (the game's SetConstraintAspectRatio(true)); "
                             L"the screen is one view");
    }
    g_camera  = nullptr;
    g_cleared = false;
}

Hold* HoldOf(const void* component) noexcept
{
    const auto found = std::find_if(g_holds.begin(), g_holds.end(),
                                    [component](const Hold& hold) { return hold.component == component; });
    return found == g_holds.end() ? nullptr : &*found;
}

/// The view whose main camera is `component` (its index in `managers`, read into `camera`), or managers.size() when
/// none is.
std::size_t ViewOf(std::span<void* const> managers, const void* component, MainCamera& camera) noexcept
{
    for (std::size_t view = 0; view < managers.size(); ++view)
    {
        if (managers[view] != nullptr && ReadMainCamera(managers[view], camera) && camera.component == component)
        {
            return view;
        }
    }
    return managers.size();
}

/// While a movie plays (`why`, for the log): each view's main camera held to 16:9 (a camera already held when the
/// moment began is left as it is, not recorded; a recorded one the game set free again is held again).
void HoldForMoment(std::span<void* const> managers, const wchar_t* why) noexcept
{
    // A held camera no longer listed (a leave, a world change during a long hold) is forgotten, freeing its record.
    for (Hold& hold : g_holds)
    {
        MainCamera camera;
        if (hold.component != nullptr && ViewOf(managers, hold.component, camera) == managers.size())
        {
            hold = {};
        }
    }
    for (std::size_t view = 0; view < managers.size(); ++view)
    {
        MainCamera camera;
        if (managers[view] == nullptr || !ReadMainCamera(managers[view], camera) || camera.constrained)
        {
            continue;
        }
        Hold* const recorded = HoldOf(camera.component);
        Hold* const slot     = recorded != nullptr ? recorded : HoldOf(nullptr);
        if (slot == nullptr)
        {
            Note(g_holdWarned, false, L"camera shape: no record left for view {}'s main camera; it fills its view while {}",
                 view + 1, why);
            continue;
        }
        if (!list::HoldView(static_cast<UObject*>(managers[view]), true))
        {
            Note(g_holdWarned, false, L"camera shape: view {}'s main camera could not be held to 16:9 while {} (tried again each "
                                      L"tick)",
                 view + 1, why);
            continue;
        }
        if (recorded == nullptr)
        {
            *slot = {camera.component, view == 0, view == 0 && g_cleared && g_camera == camera.component};
        }
        Note(g_holdWarned, true, L"camera shape: view {}'s main camera holds its picture to 16:9 while {} (the game's "
                                 L"SetConstraintAspectRatio(true)): barred inside that view, as single player shows it",
             view + 1, why);
    }
}

/// After the moment: each camera held for it, still listed and still held, given back as it was found (filled); player
/// 1's stays held instead when the screen is one view and the rule above had cleared it (that rule's own result). A
/// camera no longer listed, or changed by the game, is forgotten; a refused give-back stays recorded.
void GiveBack(std::span<void* const> managers, bool fill) noexcept
{
    for (Hold& hold : g_holds)
    {
        if (hold.component == nullptr)
        {
            continue;
        }
        MainCamera        camera;
        const std::size_t view = ViewOf(managers, hold.component, camera);
        if (view == managers.size() || !camera.constrained)
        {
            hold = {};
            continue;
        }
        const bool cleared = view == 0 && hold.playerOne && hold.cleared;
        const bool keep    = cleared && !fill;
        if (!keep && !list::FillView(static_cast<UObject*>(managers[view])))
        {
            Note(g_holdWarned, false, L"camera shape: view {}'s main camera could not be given back; it keeps 16:9 bars (tried "
                                      L"again each tick)",
                 view + 1);
            continue;
        }
        if (view == 0 && !keep)
        {
            g_camera  = camera.component;  // player 1's: the rule above's record as it was before the moment
            g_cleared = cleared;
        }
        Note(g_holdWarned, true, L"camera shape: view {}'s main camera given back: {}", view + 1,
             keep ? L"held to 16:9 still, the screen is one view" : L"fills its view again");
        hold = {};
    }
}

std::wstring Reading()
{
    std::wstring held;
    for (const Hold& hold : g_holds)
    {
        if (hold.component != nullptr)
        {
            held += std::format(L"{}{}{}", held.empty() ? L"" : L", ", hold.component, hold.playerOne ? L" (player 1's)" : L"");
        }
    }
    return std::format(L"movie bars {}; a movie entry plays: {}{}; its frames {} (drawn {}, last at intensity "
                       L"{:.2f}); held {}: {}; player 1's camera {}; it fills its view {}",
                       g_movieBars ? L"on" : L"off", g_moviePlays ? L"yes" : L"no",
                       g_wrongShape ? L" (the game's test is not the expected function)" : L"",
                       g_pictureGone ? L"stopped" : g_framesSeen ? L"drawn" : L"not seen", g_framesDrawn,
                       render::movie_frame::LastIntensity(),
                       g_holding != nullptr ? std::format(L"while {}", g_holding) : std::wstring(L"for nothing"),
                       held.empty() ? std::wstring(L"none") : held,
                       g_cleared ? L"cleared by the mod (set back at one view)" : L"not cleared by the mod",
                       g_fill == Fill::Scene   ? L"for a real-time scene in one window"
                       : g_fill == Fill::Views ? L"for two or more views"
                                               : L"for nothing (one view)");
}

/// A switch of this module on the console.
void RegisterSwitch(const wchar_t* name, const wchar_t* help, bool& value) noexcept
{
    using control::Value;
    control::Register({.name  = name,
                       .shape = control::Shape::OnOff,
                       .help  = help,
                       .set   = [name, &value](const Value& v) {
                           value = std::get<bool>(v);
                           platform::Log(L"camera shape: {} {}", name, value ? L"on" : L"off");
                           return control::Outcome{};
                       },
                       .get = [&value] { return Value{value}; }});
}

}  // namespace

bool ReadMainCamera(const void* manager, MainCamera& out) noexcept
{
    const auto*   component = reinterpret_cast<const std::uint8_t*>(list::MainCameraComponent(manager));
    std::uint32_t flags     = 0;
    float         aspect    = 0.0f;
    if (component == nullptr || !platform::Read(component + facts::kCameraComponentFlags, flags) ||
        !platform::Read(component + facts::kCameraComponentAspect, aspect))
    {
        return false;
    }
    out = {component, (flags & 1u) != 0, aspect};
    return true;
}

bool Install(const platform::GameImage&) noexcept
{
    RegisterSwitch(L"movie-bars",
                   L"while a pre-rendered movie plays, every view's camera holds its picture to 16:9 (a wider view shows the "
                   L"whole movie with bars at its sides; off: the movie fills the view, cut)",
                   g_movieBars);
    control::Register({.name = L"camera-shape.state", .shape = control::Shape::Text,
                       .help = L"the main cameras' shape: whether a movie plays, what the views are held for and by which "
                               L"cameras, player 1's",
                       .get  = [] { return control::Value{Reading()}; }});
    platform::Log(L"camera shape: ready (player 1's camera held to 16:9 at one view, a real-time scene in one window excepted; "
                  L"every view's while a movie plays)");
    return true;
}

void Tick(std::span<void* const> managers, Fill fill) noexcept
{
    if (managers.empty())
    {
        return;
    }
    ++g_ticks;
    // A test that cannot answer this tick keeps the last answer: the holds are not given back and taken again.
    const bool entry = g_movieBars && MoviePlays().value_or(g_moviePlays);
    if (entry != g_moviePlays)
    {
        g_moviePlays  = entry;
        g_framesSeen  = false;
        g_lastFrameAt = g_ticks;
        platform::Log(L"camera shape: {}", entry ? L"a pre-rendered movie plays (the game's IsPlaying_TypeSpecify, MV)"
                                                 : L"no movie plays now");
    }
    // The movie's entry can outlive its picture: the real-time part of the scene takes over while the entry still
    // plays. The picture is the frames drawn; once they have been seen, a pause in them longer than the grace ends the
    // movie for the views (with none seen yet, the entry alone holds).
    if (const std::uint32_t drawn = render::movie_frame::FramesDrawn(); drawn != g_framesDrawn)
    {
        g_framesDrawn = drawn;
        g_framesSeen  = g_moviePlays;
        g_lastFrameAt = g_ticks;
        // The strength the movie is drawn at, in tenths at Debug: a fade into or out of the movie shows as steps.
        if (const int tenths = static_cast<int>(render::movie_frame::LastIntensity() * 10.0f + 0.5f); tenths != g_intensityTenths)
        {
            g_intensityTenths = tenths;
            platform::LogDebug(L"camera shape: the movie drawn at intensity {:.1f}", tenths / 10.0f);
        }
    }
    const bool pictureGone = g_framesSeen && g_ticks - g_lastFrameAt > kFrameGraceTicks;
    const bool plays       = entry && !pictureGone;
    if (pictureGone != g_pictureGone)
    {
        g_pictureGone = pictureGone;
        if (pictureGone && entry)
        {
            platform::Log(L"camera shape: the movie's frames stopped while its entry still plays (the real-time scene took over; "
                          L"the last drawn at intensity {:.2f})",
                          render::movie_frame::LastIntensity());
        }
    }
    const wchar_t* holding = plays ? L"the movie plays" : nullptr;
    if (holding != g_holding)
    {
        g_holding    = holding;
        g_holdWarned = false;
    }
    // A real-time scene in one window keeps player 1's camera filled: the split's fill carries on into it with no change
    // of the camera, so the reason is logged on its own.
    if (fill != g_fill)
    {
        if (fill == Fill::Scene || g_fill == Fill::Scene)
        {
            platform::Log(L"camera shape: {}", fill == Fill::Scene ? L"a real-time scene in one window: player 1's view keeps the "
                                                                     L"window's width"
                                                                   : L"the real-time scene in one window ended");
        }
        g_fill = fill;
    }
    if (holding != nullptr)
    {
        HoldForMoment(managers, holding);
    }
    else
    {
        GiveBack(managers, fill != Fill::None);
    }
    MainCamera camera;
    if (managers[0] == nullptr || !ReadMainCamera(managers[0], camera))
    {
        return;
    }
    // While a hold is on, player 1's camera is the hold's: a new one (a world change) is held on its next tick, not cleared.
    TickPlayerOne(static_cast<UObject*>(managers[0]), camera, fill, g_holding != nullptr || HoldOf(camera.component) != nullptr);
}

Fill CurrentFill() noexcept
{
    return g_fill;
}

}  // namespace lss::views::main_camera_shape
