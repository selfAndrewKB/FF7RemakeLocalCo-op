#pragma once

// Player 1's main camera holds its picture to 16:9 whenever the screen shows one view, as in single player.
//
// The End camera actor constrains its picture to 16:9 (bConstrainAspectRatio set at construction), so a split view
// would show bars inside its part of the window; while two or more views fill the window the camera's constraint is
// cleared with the stock UCameraComponent::SetConstraintAspectRatio(false), and set back with the same setter when the
// screen is down to one view (every further player out, or a moment collapsed to the engine's single view). Left
// cleared, a single view in a window of another shape than the resolution option is drawn with the window's shape and
// then fitted into the option's: on a 21:9 window the picture is stretched taller (by the window's aspect over 16:9),
// and with the letterbox patch on it fills the 21:9 view at the camera's 16:9 width, cut at the top and the bottom.
//
// Only player 1's camera outlives a split: a further player's and a mirror's are spawned at the join and destroyed at
// the leave (players/local_player_list), and theirs are not drawn while the screen is one view. The camera's own value
// is respected: it is cleared only where it was set, once per camera (a new main camera, from a world change, is
// cleared on the tick it appears), and set back only where the mod cleared it and it is still clear. Logged at Info
// on each change. Game thread, outside the frame's drawing.

namespace lss::views::main_camera_shape {

/// A camera manager's main camera: its component, whether its picture is held to its aspect, and that aspect.
struct MainCamera
{
    const void* component   = nullptr;
    bool        constrained = false;
    float       aspect      = 0.0f;
};

/// Reads `manager`'s main camera (null-safe, guarded reads); false if a read fails.
bool ReadMainCamera(const void* manager, MainCamera& out) noexcept;

/// Every tick, after the frame's views are decided: `fill` = two or more views fill the window this frame.
/// `managerOne` is player 1's camera manager (null: nothing is done).
void Tick(void* managerOne, bool fill) noexcept;

}  // namespace lss::views::main_camera_shape
