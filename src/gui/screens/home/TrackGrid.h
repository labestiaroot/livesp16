// The Dual 4 × 4 asymmetric SceneView (PR-D2 D-04: RACKS 4×4 + TRACKS 4×4) of HOME and the 4 × 4 TrackTile grid of
// TRACK SETTING (UID-500…504, UID-525…531). HOME uses focus fade-out + rigid 2 lpx accent frame, live Rack/Track
// mini-VUs, SHIFT-only edit overlay, and physical Bar1..Bar4 bar focus (D-11).
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/widgets/TrackTile.h"

#include <array>
#include <cstdint>

namespace gui
{
struct UiState;
}

namespace gui::screens
{
class TrackGrid final : public Widget
{
public:
    TrackGrid(const BodyArgs&, TrackTileModel::Variant) noexcept;
    RectF bounds() const noexcept override;
    void build(DrawList&, const UiContext&) const override;
    bool handle(const hal::ControlEvent&, UiContext&) override;
    bool dirty(double nowMs) const override;
    // The tile model of track t at nowMs (also used by the tests).
    TrackTileModel model(int track, const UiContext&) const noexcept;

private:
    void bindStripForMode() const;
    void swapSelection(int picked);
    int sourceScene_ = -1;
    int sourceTrack_ = 0;
    mutable int globalSceneCursor_ = -1;
    mutable int drawnGlobalSceneCursor_ = -1;
    mutable int drawnPreviewRack_ = -1;
    mutable int drawnFocusedScene_ = -2;
    mutable int drawnShownBar_ = -1;
    mutable bool drawnShift_ = false;
    mutable std::array<double, base::kScenes> sceneBreathMs_{};
    ScreenHost* host_;
    TrackTileModel::Variant variant_;
    mutable int boundMode_ = -1;
    mutable int boundTrack_ = -1;
    mutable bool hasScrollingText_ = false;
    mutable std::array<char[12], base::kTracks> vel_{}, choke_{};
};

std::unique_ptr<Widget> makeTrackTileGrid(const ScreenSpec&, const BodyArgs&);
} // namespace gui::screens
