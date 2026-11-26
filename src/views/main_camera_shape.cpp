#include "views/main_camera_shape.h"

#include "engine_facts.h"
#include "platform/guarded.h"
#include "platform/log.h"
#include "players/local_player_list.h"

#include <cstdint>
#include <format>
#include <utility>

namespace lss::views::main_camera_shape {

namespace {

// Game thread.
const void* g_camera  = nullptr;  // the main camera cleared (or found clear) while the views filled
bool        g_cleared = false;    // the mod cleared that camera's constraint (and it is to be set back)
bool        g_warned  = false;    // a failed setter call is retried each tick and logged once

/// Logs a setter call's outcome: the change at Info, a failure once at Warning until a call succeeds.
template <class... Args>
void Note(bool done, std::wformat_string<Args...> fmt, Args&&... args) noexcept
{
    if (done || !g_warned)
    {
        platform::LogAt(done ? platform::Level::Info : platform::Level::Warning, fmt, std::forward<Args>(args)...);
    }
    g_warned = !done;
}

}  // namespace

bool ReadMainCamera(const void* manager, MainCamera& out) noexcept
{
    const auto*   component = reinterpret_cast<const std::uint8_t*>(
        players::local_player_list::MainCameraComponent(manager));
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

void Tick(void* managerOne, bool fill) noexcept
{
    MainCamera camera;
    if (managerOne == nullptr || !ReadMainCamera(managerOne, camera))
    {
        return;
    }
    auto* manager = static_cast<RC::Unreal::UObject*>(managerOne);
    if (fill)
    {
        if (camera.component == g_camera)
        {
            return;
        }
        // A new main camera: its own value is the one to respect; a failed clear leaves it unrecorded, tried again.
        g_cleared = false;
        if (camera.constrained && !players::local_player_list::FillView(manager))
        {
            Note(false, L"main camera: player 1's could not be set to fill its view; its view keeps the game's 16:9 bars "
                        L"(tried again each tick)");
            return;
        }
        g_cleared = camera.constrained;
        g_camera  = camera.component;
        if (g_cleared)
        {
            Note(true, L"main camera: player 1's fills its view (the game's SetConstraintAspectRatio(false)); two or more "
                       L"views fill the window");
        }
        return;
    }
    if (g_cleared && camera.component == g_camera && !camera.constrained)
    {
        if (!players::local_player_list::HoldView(manager, true))
        {
            Note(false, L"main camera: player 1's could not be held to 16:9 again; a window of another shape shows its picture "
                        L"stretched (tried again each tick)");
            return;
        }
        Note(true, L"main camera: player 1's holds its picture to 16:9 again (the game's SetConstraintAspectRatio(true)); the "
                   L"screen is one view");
    }
    g_camera  = nullptr;
    g_cleared = false;
}

}  // namespace lss::views::main_camera_shape
