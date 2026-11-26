#pragma once

// Lays Square's HUD out inside the part of its UI image a split view shows, so each half shows the whole HUD,
// anchored as a native screen of the half's shape, with its world markers on their objects (hud/overlay_band.h has
// the arithmetic; research/RE-hud-split.md, RE-hud-overlay-pass.md).
//
// Two calls of the overlay's own per-frame render (SEndRootOverlay__RenderToInGameUILayer, game thread)
// are redirected (platform/call_redirect.h); both pass the game's values through unless the split is shown and the
// band is on:
//   - EndUI__GetInGameUIRect returns the band the view's cover fit shows instead of the whole image,
//     so the widget tree lays itself out at the band's size and anchors (a native 32:9 screen for a top/bottom half).
//     The call crosses a 16-byte block, so it is installed from the game thread, outside the render (Tick);
//   - FEndMenuRenderer__FindOrAddNamedLayerEntry: after it, the entry's matrix gets the terms that draw
//     that layout into the band unstretched (the game's matrix ignores the rect's Min), and the overlay's marker host
//     rect becomes the pass's player's view: origin and size in window pixels, and the host scale that keeps markers on
//     their objects. Square's own OnPaint fallback sets the host rect to the first player's view rect; the delegate
//     path uses the whole window only because single player's view is the window (RE-hud-split.md). The HUD
//     ticks, which run before the next render, read these values.
// A few of the render's and the placements' own 16:9 assumptions change with it (hud/layout_code.h: the centred frame, the
// off-screen arrows' edges, the layout scale), so a band narrower than 16:9 lays out at its width.
// Each pass lays out for its own column's view (hud/overlay_pass.h): column 0's, player 1's, in the game's own render,
// or a further column's in that column's pass (hud/second_image.h), whose entry gets the column's name, and whose submit
// is left to player 1's pass.
// Game thread only.

#include "hud/overlay_pass.h"

#include <array>

namespace lss::platform {
class GameImage;
}

namespace lss::hud::overlay_layout {

/// A local player's view as fractions of the window (ULocalPlayer Origin and Size), the shape its camera holds its
/// picture to inside it (0: the picture fills the view), and the shape of the centred part the HUD is laid out in (0:
/// the whole visible part; a menu page made for 16:9 on a wider view).
struct ViewShare
{
    float originX       = 0.0f;
    float originY       = 0.0f;
    float sizeX         = 1.0f;
    float sizeY         = 1.0f;
    float pictureAspect = 0.0f;
    float layoutAspect  = 0.0f;
};
/// One per column (index = column).
using ViewShares = std::array<ViewShare, overlay_pass::kMaxColumns>;

/// Checks the two call sites and the contain-scale leaf, installs the entry redirect and arms the rect redirect
/// (installed by the next Tick). False (logged) if anything differs: the HUD keeps the game's layout.
bool Install(const platform::GameImage& image) noexcept;
/// Puts the calls back (the rect call only from the game thread). At unload.
void Remove() noexcept;

/// Game thread, every engine tick before the frame's render: installs the rect call once, and records whether the
/// split is shown and the view of each of the `count` columns with a view (a further column's for its pass,
/// hud/second_image.h; the columns beyond are the whole window).
void Tick(bool splitShown, const ViewShares& shares, int count) noexcept;

/// The overlay's marker host set (+0x388..+0x3A8: the UI rect's Min, the host origin, the UI size, the host size, the
/// host scale), which every HUD placement reads.
struct HostValues
{
    float min[2] = {}, origin[2] = {}, ui[2] = {}, size[2] = {}, scale = 0.0f;
};

/// A further column's host set lent to placements made outside the render (hud/marker_replay.h, the minimap's seat
/// tick), and the set that stood before put back after them. The standing set is what the game's own placements of
/// this tick read (the last render left it), so putting it back serves player 1's placements whether or not its
/// column has laid out in the band yet. Game thread.
class HostSetScope
{
public:
    /// Saves the standing set (nothing is lent without it).
    HostSetScope() noexcept;
    /// Puts the standing set back if a column's was lent and not yet put back.
    ~HostSetScope();
    HostSetScope(const HostSetScope&)            = delete;
    HostSetScope& operator=(const HostSetScope&) = delete;

    /// Writes column `column`'s set, as that column's pass last laid it out, into the overlay. False, writing nothing,
    /// without the standing set saved, before the column's pass has run with the band, or once its layout is not
    /// applied (the band off or unusable) or the split ends: the placements then stand aside.
    bool Lend(int column) noexcept;
    /// Puts the standing set back now. True when it is in the overlay again (or none was lent).
    bool Restore() noexcept;

private:
    HostValues saved_{};
    bool       hasSaved_ = false;
    bool       lent_     = false;
};

/// Whether the last overlay render laid the HUD out in a band. Game thread.
bool BandApplies() noexcept;

/// The `hud-band` switch (on at start).
void SetBandEnabled(bool on) noexcept;
bool BandEnabled() noexcept;

}  // namespace lss::hud::overlay_layout
