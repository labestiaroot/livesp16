// ScaleMap and PadMap (07-ui-design/screens/playback.md "SET SCALE"; UID-711…713; PAD-010…013, PAD-020).
//   ScaleMap  the degree map panel 224, 152, 304 × 456 (surface-1, radius 8): the 52 degrees AREA reaches (−24…+27,
//             the stock's keyboard of 52 keys) in 13 rows × 4 cells 64 × 30 (4 apart) from (240, 160), top row =
//             highest degrees; in-scale degrees in the track colour at 35 %, octave roots at 100 %, the root (degree 0)
//             with an accent corner notch (the manual's dog-ear), the selected key (`selectedDegree`, the manual's 1.6:
//             the key last played from a pad, the root until then) text-1; the pads' 16 degrees from AREA each outlined
//             2 lpx text-1. A touch on a degree moves AREA there (pad 1 plays it; degreeAt). A played degree flashes
//             (pad-flash) when `flashDegree` ≥ 0.
//   PadMap    the 4 × 4 pad map 544, 152, 720 × 448 (cells 168 × 100, 16 apart) in pad order (pad 1 bottom-left,
//             UID-005): label = the semitone offset from the root (`0`, `+2`, value style) or, on MIDI tracks, the
//             note name (`C5`, UID-713); the selected key's pad text-1 with the on-accent label; the root pad an accent
//             corner notch (dog-ear) and `ROOT · PAD 1`; octave pads (and the root when another key is selected) in
//             the track colour; others the track colour at 35 % over surface-2; a hit pad flashes (`flashPad`).
// Pure drawing from the engine's scale tables (core/util/scales); no allocation.
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Widget.h"

#include <cstdint>

namespace gui
{
struct ScaleMapModel
{
    std::uint16_t mask = 0xFFF;   // params::display::scales::scaleMask(scale.type)
    int area = 0;                 // AREA (scale.window / midi.scale.area): the degree of pad 1, −24…+12
    std::uint32_t colour = 0;     // track colour
    int flashDegree = -1000;      // degree hit, flashing since flashSinceMs
    double flashSinceMs = -1e9;
    int selectedDegree = 0;       // the selected key's degree (params::display::scales::degreeOf; kNoDegree = none shown)
};

struct PadMapModel
{
    std::uint16_t mask = 0xFFF;
    int area = 0, keyShift = 0;
    bool midi = false;            // note names from rootNote (SET SCALE (MIDI))
    int rootNote = 60;
    std::uint32_t colour = 0;
    int flashPad = -1;            // 0–15
    double flashSinceMs = -1e9;
    int selectedDegree = 0;       // the selected key's degree (params::display::scales::degreeOf; kNoDegree = none shown)
};

class ScaleMap
{
public:
    static constexpr RectF kPanel{224, layout::contentTop, 304, layout::contentH};
    static constexpr float kX = 240, kY = 160, kCellW = 64, kCellH = 30, kGap = 4, kPitch = kCellH + 4;
    static constexpr int kColumns = 4;
    static void draw(DrawList&, const UiContext&, const ScaleMapModel&, RectF panel = kPanel);
    static RectF cell(int degree, RectF panel = kPanel) noexcept;          // degree kMinWindow…kMinWindow + kMapDegrees − 1
    static int degreeAt(float x, float y, RectF panel = kPanel) noexcept; // scales::kNoDegree outside
};

class PadMap
{
public:
    static constexpr RectF kPanel{544, layout::contentTop, 720, layout::contentH};
    static constexpr float kCellW = 168, kGap = 16, kCellH = (kPanel.h - 3 * kGap) / 4; // 4 rows over the panel
    static void draw(DrawList&, const UiContext&, const PadMapModel&, RectF panel = kPanel);
    static RectF cell(int pad, RectF panel = kPanel) noexcept; // pad 0 bottom-left
    static int padAt(float x, float y, RectF panel = kPanel) noexcept; // −1 outside
};
} // namespace gui
