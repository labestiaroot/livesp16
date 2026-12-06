// The 4 × 4 TrackTile grid of HOME and TRACK SETTING (v1 ui/screens/home/TrackGrid.h; home.md, track-setting.md;
// UID-500…504, UID-525…531): tiles in pad order at the fixed grid (layout::trackTile), selection following taps and
// the rotary (wraps 1 → 16), trigger flashes and mini levels from the feeds (UID-503). HOME opens TRACK MENU on a
// second tap or a rotary push (UID-155, UI-401). In TRACK SETTING, choose a pair of pads to exchange their tracks.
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
    void syncFocusState(const UiState&) const noexcept;
    void bindStripForMode() const;
    void swapSelection(int picked);
    int sourceScene_ = -1;
    int sourceTrack_ = 0;
    mutable int globalSceneCursor_ = -1;
    mutable int drawnGlobalSceneCursor_ = -1;
    mutable int deviceTab_ = 0; // 0 = MST, 1 = SCN, 2 = TRK
    mutable int selectedSlot_ = 0;
    mutable int devicePage_ = 0;
    mutable int lastFocusedScene_ = -1;
    mutable int lastSelectedTrack_ = 1;
    mutable int drawnDeviceTab_ = -1;
    mutable int drawnSelectedSlot_ = -1;
    mutable int drawnDevicePage_ = -1;
    mutable std::array<double, base::kScenes> sceneBreathMs_ {};
    mutable std::array<StripSpec, 2> deviceStrip_ {};
    mutable int deviceStripFlip_ = 0;
    mutable bool deviceStripActive_ = false;
    ScreenHost* host_;
    TrackTileModel::Variant variant_;
    mutable int boundMode_ = -1;
    mutable int boundTab_ = -1;
    mutable int boundSlot_ = -1;
    mutable int boundPage_ = -1;
    mutable int boundTrack_ = -1;
    mutable std::uint32_t boundChainChanges_ = 0;
    mutable bool boundHadChain_ = false;
    mutable std::array<char[12], base::kTracks> vel_ {}, choke_ {};
};

std::unique_ptr<Widget> makeTrackTileGrid(const ScreenSpec&, const BodyArgs&);
} // namespace gui::screens
