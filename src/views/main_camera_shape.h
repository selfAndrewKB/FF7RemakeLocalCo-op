#pragma once

// Each view's main camera holds its picture to 16:9 where single player would: player 1's when the screen shows one view
// (a real-time scene in one window with further players in excepted, below), and every view's while a pre-rendered
// movie plays.
//
// The End camera actor constrains its picture to 16:9 (bConstrainAspectRatio set at construction), so a split view
// would show bars inside its part of the window; while two or more views fill the window the camera's constraint is
// cleared with the stock UCameraComponent::SetConstraintAspectRatio(false), and set back with the same setter when the
// screen is down to one view (every further player out, or a moment collapsed to the engine's single view). Left
// cleared, a single view in a window of another shape than the resolution option is drawn with the window's shape and
// then fitted into the option's: on a 21:9 window the picture is stretched taller (by the window's aspect over 16:9),
// and with the letterbox patch on it fills the 21:9 view at the camera's 16:9 width, cut at the top and the bottom.
//
// A real-time scene is the exception (views/whole_screen_rules.h IsScene): in one window with further players in, the
// letterbox patch is on, and a scene the game collapses to the single view keeps player 1's camera filled, so the
// scene shows at the window's width as a monitor row's wider column shows it, the view keeping the camera's vertical
// FOV (views/split_fov.h, the views in the window's own pixels). Menus and movies are still held to 16:9 (a movie by
// the hold below, which takes the camera whatever this rule wants).
//
// Only player 1's camera outlives a split: a further player's and a mirror's are spawned at the join and destroyed at
// the leave (players/local_player_list), and theirs are not drawn while the screen is one view. The camera's own value
// is respected: it is cleared only where it was set, once per camera (a new main camera, from a world change, is
// cleared on the tick it appears), and set back only where the mod cleared it and it is still clear.
//
// A pre-rendered movie is one 16:9 frame that each view's last pass fits to the view by a centred cover fit
// (research/RE-movie-view.md), so a view of another shape (a monitor row's 21:9 column) loses the movie's top and
// bottom. While the game's own test says a movie plays (the reflected UEndCutAPI::IsPlaying_TypeSpecify, MV alone) and
// its frames are drawn (render/movie_frame.h: the entry outlives the picture when the real-time scene takes over),
// every view's main camera is held to 16:9 with the same setter: with the letterbox patch on, the engine then
// bars the picture inside that view's own part of the window, as single player shows it on that monitor; a 16:9 view is
// unchanged. Afterwards each camera held for it and still held is given back: a further player's and a mirror's
// filled, player 1's as the rule above wants it then.
//
// Logged at Info on each change. Switch `movie-bars on|off` (on), reading `camera-shape.state`. Game thread,
// outside the frame's drawing.

#include <cstdint>
#include <span>

namespace lss::platform {
class GameImage;
}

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

/// Registers the switch and the reading. Always true (the movie test is looked up on its first use).
bool Install(const platform::GameImage& image) noexcept;

/// Why player 1's camera fills its view this frame, if it does.
enum class Fill : std::uint8_t
{
    None,   // one view: held to 16:9
    Views,  // two or more views fill the window
    Scene,  // a real-time scene in one window while further players are in: the window's width
};

/// Every tick, after the frame's views are decided: `managers` each view's camera manager in the engine list's order
/// (player 1's first; null entries are skipped; an empty span does nothing), `fill` why player 1's camera fills its
/// view this frame.
void Tick(std::span<void* const> managers, Fill fill) noexcept;

/// Why player 1's camera fills its view, as the last Tick was told (the HUD lays a real-time scene's single view out for
/// the window's shape: hud/overlay_layout.h). Game thread.
Fill CurrentFill() noexcept;

}  // namespace lss::views::main_camera_shape
