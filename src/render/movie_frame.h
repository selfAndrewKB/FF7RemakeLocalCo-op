#pragma once

// The pre-rendered movie in every view (research/RE-movie-view.md).
//
// A movie is not a widget and not a material: the media texture's frame is stored once per frame in the renderer's
// composite source (FSceneRenderTargets+0x120), the screen filter's image-effects component raises the composite
// intensity to 1 in every view's post-process settings (a world volume), and each view's final tonemap pass draws
// that texture over its own rectangle. FPostProcessing::Process ends with an unconditional release of the source,
// once per view, so the first view consumes the frame and the second view's final pass binds the black fallback:
// the mirror player's column was black through the opening (seen live). Square Enix guards its other
// per-family target in the same function with a last-view test; the composite source did not get it.
// The one call is redirected (platform/call_redirect.h, the five bytes inside one block) and runs the game's own
// release only for the family's last view, which hud/ui_targets' post-process wrapper names (it sees every view's
// order in the Render). Nothing else changes: the lifetime is single player's, one release per frame, after the
// last composite. Render thread. Switch `movie-frame on|off` (on), reading `movie-frame.state`.

#include <cstdint>

namespace lss::platform {
class GameImage;
}

namespace lss::render::movie_frame {

/// Checks the call and the release function's bytes and redirects the call. False (logged) if they differ; the
/// second view then keeps the black movie column.
bool Install(const platform::GameImage& image) noexcept;
/// Puts the call back (unload, with the split off).
void Remove() noexcept;

/// Render thread, from the post-process wrapper: the view about to be post-processed (`view`, its FViewInfo) is the
/// family's last (or the order is unknown, which releases as the game does), and its end. The last view counts the
/// frame as one with a movie drawn when the source is set and the view draws it at an intensity above 0.
void BeginView(bool last, const void* view) noexcept;
void EndView() noexcept;

/// The frames a movie was drawn in so far (any thread): a movie on screen advances it every frame, and it stops when the
/// movie's picture leaves the screen, while the game's cutscene entry for the movie can play on.
std::uint32_t FramesDrawn() noexcept;

/// The intensity the last counted frame drew the movie at (any thread; 0 before the first).
float LastIntensity() noexcept;

void SetEnabled(bool on) noexcept;
bool Enabled() noexcept;

}  // namespace lss::render::movie_frame
