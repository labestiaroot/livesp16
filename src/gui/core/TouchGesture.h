// Touch gesture primitives and global touch-overlay builder (PR-B4A):
// zero-jump 1D/2D parameter pickup (Relative / Catch + SHIFT Direct Set),
// universal vertical touch scroll, horizontal slot reorder, and a floating
// numeric tooltip / crosshair / catch-ghost overlay clamped to the 1280x768 canvas.
//
// Zero heap allocations (no std::string / std::vector), zero engine/ or app/ dependencies.
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Widget.h"
#include "gui/render/DrawList.h"
#include "gui/theme/Theme.h"

#include <cstdint>
#include <string_view>

namespace gui::touch
{
inline constexpr float kDragThresholdLpx = 10.0f;
inline constexpr float kScrollThresholdLpx = 12.0f;
inline constexpr float kMinHitTargetLpx = 48.0f;
inline constexpr float kTooltipOffsetYLpx = 44.0f;

enum class PickupMode : std::uint8_t
{
    Relative = 0,
    Catch = 1
};

enum class GesturePhase : std::uint8_t
{
    Idle = 0,
    Armed,
    Catching,
    Dragging,
    DirectSet
};

struct PickupResult
{
    GesturePhase phase = GesturePhase::Idle;
    bool valueChanged = false;
    bool justCaught = false;
    bool wasCleanTap = false;
    float value01 = 0.0f;
};

struct Pickup2DResult
{
    GesturePhase phase = GesturePhase::Idle;
    bool valueChanged = false;
    bool justCaught = false;
    bool wasCleanTap = false;
    float x01 = 0.0f;
    float y01 = 0.0f;
};

class TouchPickup1D
{
public:
    PickupResult begin(float fingerPos, float currentValue01, float trackMinPos, float trackMaxPos, bool inverted,
                       PickupMode mode, bool shiftHeld) noexcept;
    PickupResult move(float fingerPos, bool shiftHeld) noexcept;
    PickupResult end() noexcept;
    void cancel() noexcept;

    GesturePhase phase() const noexcept { return phase_; }
    float startValue01() const noexcept { return startValue01_; }
    int catchDirection() const noexcept;
    bool active() const noexcept { return phase_ != GesturePhase::Idle; }

private:
    float posTo01(float pos) const noexcept;
    float dirSign() const noexcept;
    float absSpan() const noexcept;

    GesturePhase phase_ = GesturePhase::Idle;
    PickupMode mode_ = PickupMode::Relative;
    bool inverted_ = false;
    float trackMin_ = 0.0f;
    float trackMax_ = 1.0f;
    float startPos_ = 0.0f;
    float startPos01_ = 0.0f;
    float startValue01_ = 0.0f;
    float currentValue01_ = 0.0f;
    float lastFingerPos_ = 0.0f;
    float lastPos01_ = 0.0f;
};

class TouchPickup2D
{
public:
    Pickup2DResult begin(float fx, float fy, float curX01, float curY01, RectF trackRect, bool invertY, PickupMode mode,
                         bool shiftHeld) noexcept;
    Pickup2DResult move(float fx, float fy, bool shiftHeld) noexcept;
    Pickup2DResult end() noexcept;
    void cancel() noexcept;

    GesturePhase phase() const noexcept { return phase_; }
    float startX01() const noexcept { return startX01_; }
    float startY01() const noexcept { return startY01_; }
    int catchDirX() const noexcept;
    int catchDirY() const noexcept;
    bool active() const noexcept { return phase_ != GesturePhase::Idle; }

private:
    float xTo01(float fx) const noexcept;
    float yTo01(float fy) const noexcept;

    GesturePhase phase_ = GesturePhase::Idle;
    PickupMode mode_ = PickupMode::Relative;
    bool invertY_ = true;
    RectF trackRect_{};
    float startFx_ = 0.0f;
    float startFy_ = 0.0f;
    float startPosX01_ = 0.0f;
    float startPosY01_ = 0.0f;
    float startX01_ = 0.0f;
    float startY01_ = 0.0f;
    float curX01_ = 0.0f;
    float curY01_ = 0.0f;
    float lastFx_ = 0.0f;
    float lastFy_ = 0.0f;
    float lastX01_ = 0.0f;
    float lastY01_ = 0.0f;
    bool crossedX_ = false;
    bool crossedY_ = false;
};

class TouchScroll
{
public:
    struct ScrollResult
    {
        bool dragging = false;
        int deltaRows = 0;
        bool wasCleanTap = false;
    };

    void begin(float fingerY, float rowHeightLpx) noexcept;
    ScrollResult move(float fingerY, bool shiftHeld) noexcept;
    ScrollResult end() noexcept;
    void cancel() noexcept;

    bool isDragging() const noexcept { return dragging_; }
    bool active() const noexcept { return active_; }

private:
    bool active_ = false;
    bool dragging_ = false;
    float startY_ = 0.0f;
    float lastY_ = 0.0f;
    float accumPx_ = 0.0f;
    float rowH_ = kMinHitTargetLpx;
};

class TouchReorder
{
public:
    struct ReorderResult
    {
        bool dragging = false;
        int sourceSlot = -1;
        int targetSlot = -1;
        bool committed = false;
        bool wasCleanTap = false;
    };

    void begin(float fingerX, int slotIndex, float slotPitchLpx, int slotCount) noexcept;
    ReorderResult move(float fingerX) noexcept;
    ReorderResult end() noexcept;
    void cancel() noexcept;

    bool isDragging() const noexcept { return dragging_; }

private:
    bool active_ = false;
    bool dragging_ = false;
    float startX_ = 0.0f;
    float slotPitch_ = 1.0f;
    int slotCount_ = 0;
    int sourceSlot_ = -1;
    int targetSlot_ = -1;
};

struct TouchOverlayState
{
    bool active = false;
    float fingerX = 0.0f;
    float fingerY = 0.0f;
    char label[32]{};
    char valueText[32]{};
    GesturePhase phase = GesturePhase::Idle;
    float ghostValue01 = 0.0f;
    int catchDir = 0;
    RectF targetRect{};
    bool showCrosshair = false;

    void setText(std::string_view lbl, std::string_view val) noexcept;
};

void buildTouchOverlay(DrawList& out, const tokens::Palette& pal, const TouchOverlayState& state,
                       const TextMeasure& measure = nullptr) noexcept;
} // namespace gui::touch
