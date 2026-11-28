// Single-Touch Magnetic Drag Lock (03-gpu-ui-rendering-and-freesp16-ux.md §5.3.2, WF-12).
// Prevents accidental channel jumps under booth vibration and engages 0.25x Fine-Scrub when SHIFT is held
// or lateral/radial finger drift exceeds threshold. Pure per-instance state (zero static mutable globals,
// zero heap allocations, minimum 44 lpx hit targets on the 1280x768 canvas / 800x480 physical LCD).
#pragma once

#include "ui/render/DrawList.h"
#include "ui/widgets/Widget.h"

#include <cstdint>
#include <string_view>

namespace ui
{
enum class DragAxis : std::uint8_t
{
    Vertical,
    Horizontal,
    XY2D
};

class MagneticDragLock
{
public:
    static constexpr float kMinHitLpx = 44.0f;
    static constexpr float kFineScrubMultiplier = 0.25f;
    static constexpr float kDefaultFineThresholdLpx = 64.0f; // 40 px physical @ 1.6x canvas scale
    static constexpr float kReleaseDeadbandLpx = 1.6f;       // 1 px physical deadband on release
    static constexpr int kAntiBounceFrames = 4;              // 4 x 3 ms = 12 ms hysteresis

    static RectF expandedHitRect(RectF visual, float minSizeLpx = kMinHitLpx) noexcept;

    void reset() noexcept;

    bool begin(int targetId, DragAxis axis, float xLpx, float yLpx, float initialValue01, float spanLpx = 200.0f,
               float initialY01 = 0.0f) noexcept;

    bool drag(float xLpx, float yLpx, bool shiftHeld, float fineThresholdLpx = kDefaultFineThresholdLpx) noexcept;

    bool end(float xLpx, float yLpx) noexcept;

    // Optional anti-bounce filter for callers feeding raw 3 ms SPI contact frames; returns true when released.
    bool sampleContact(bool contactPresent) noexcept;

    bool locked() const noexcept { return locked_; }
    int lockedId() const noexcept { return locked_ ? lockedId_ : -1; }
    DragAxis axis() const noexcept { return axis_; }
    bool fineScrub() const noexcept { return locked_ && fineScrub_; }
    float value01() const noexcept { return valueX_; }
    float valueX01() const noexcept { return valueX_; }
    float valueY01() const noexcept { return valueY_; }
    float anchorX() const noexcept { return anchorX_; }
    float anchorY() const noexcept { return anchorY_; }
    float lateralDriftLpx() const noexcept { return lateralDriftLpx_; }

    static void drawLockOverlay(DrawList& dl, const UiContext& ctx, RectF laneRect, std::uint32_t colour,
                                bool fineScrub);
    static void drawHeaderBadge(DrawList& dl, const UiContext& ctx, RectF badgeRect, std::uint32_t colour,
                                std::string_view label, std::string_view readout, bool fineScrub);

private:
    bool locked_ = false;
    int lockedId_ = -1;
    DragAxis axis_ = DragAxis::Vertical;
    float anchorX_ = 0.0f;
    float anchorY_ = 0.0f;
    float lastX_ = 0.0f;
    float lastY_ = 0.0f;
    float spanLpx_ = 200.0f;
    float valueX_ = 0.0f;
    float valueY_ = 0.0f;
    float lateralDriftLpx_ = 0.0f;
    bool fineScrub_ = false;
    int releaseStreak_ = 0;
};
} // namespace ui
