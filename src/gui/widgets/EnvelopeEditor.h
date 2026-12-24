// EnvelopeEditor (07-ui-design/screens/amp-envelope-lfo.md "AMP ENVELOPE"; UI-230…234): the ADSR/AHR graph in the
// 224, 152, 1040 × 456 panel — plot 256, 184, 976 × 376 (x = time over the fitted window, y = level, VELOCITY at the
// top), time ticks every 1/5 of the window with labels at y 584, the level label at (248, 188), the 2 lpx
// track-colour polyline with a 12 % fill (LINEAR segments straight, CURVE segments bowed), the A / D / S / R handles
// (28 × 28 visual, >= 44 × 44 touch hit rect on 4-lpx grid, `∞` sub-caption at INFINITY), the accent ring on the
// active handle, the GATE "pad release" marker, the locked shape as a dashed mod polyline while a step is held, and
// a playhead dot.
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Widget.h"

#include <cstdint>

namespace gui
{
enum class EnvCurve : std::uint8_t
{
    Linear,
    Curve
};

struct EnvelopeModel
{
    float attackS = 0, holdS = 0, releaseS = 0, peak = 1; // hold measured from the trigger (includes the attack)
    bool holdInf = true, releaseInf = false, sync = false;
    EnvCurve a = EnvCurve::Linear, r = EnvCurve::Linear;
    float playheadS = -1; // < 0 = none
    int activeHandle = 1; // 0 A, 1 D, 2 S, 3 R, −1 none
    const EnvelopeModel* lockGhost = nullptr;
    float windowS = 1;  // fitted time window of the plot
    int velocity = 127; // level label
    bool gate = false;  // GATE trigger mode: pad-release marker at the end of hold / sustain
    float bpm = 120;    // SYNC on: the time axis in note values at this tempo (UID-728)
    std::uint32_t colour = 0;
    double decayS = 0.0;
    float sustain01 = 1.0f;

    constexpr bool isAdsrActive() const noexcept { return decayS > 0.0 || sustain01 < 0.999f; }
};

class EnvelopeEditor
{
public:
    static constexpr int kHandleCount = 4; // 0 = A, 1 = D, 2 = S, 3 = R
    static constexpr RectF kPanel{224, layout::contentTop, 1040, layout::contentH},
        kPlot{256, kPanel.y + 32, 976, kPanel.h - 80};
    static constexpr RectF plotOf(RectF panel) noexcept
    {
        return {panel.x + 32.0f, panel.y + 32.0f, panel.w - 64.0f, panel.h - 80.0f};
    }
    static void draw(DrawList&, const UiContext&, const EnvelopeModel&, RectF panel = kPanel);
    // Visual 28 × 28 rect for handle 0..3 (A, D, S, R).
    static RectF handleRect(const EnvelopeModel&, int handle, RectF panel = kPanel) noexcept;
    // >= 44 × 44 lpx touch hit rect aligned to 4-lpx grid, guaranteed non-overlapping across 0..3.
    static RectF handleHitRect(const EnvelopeModel&, int handle, RectF panel = kPanel) noexcept;
    // The window that puts the release end at ≈ 85 % of the plot, rounded to 100 ms / 1 s / 5 s steps.
    static float fitWindow(const EnvelopeModel&) noexcept;
    // x of time s, y of level 0–1 in the plot.
    static float xOf(const EnvelopeModel& m, float s, RectF panel = kPanel) noexcept;
    static float yOf(float level01, RectF panel = kPanel) noexcept;
    // Canonical envelope stage timestamps (in seconds from trigger).
    static float holdAnchorS(const EnvelopeModel& m) noexcept;
    static float sustainStartS(const EnvelopeModel& m) noexcept;
    static float sustainEndS(const EnvelopeModel& m) noexcept;
    static float releaseEndS(const EnvelopeModel& m) noexcept;
    // A small envelope thumbnail (TRACK MENU card): shape only, fitted to `r`.
    static void drawThumb(DrawList&, const UiContext&, RectF r, const EnvelopeModel&);
};
} // namespace gui
