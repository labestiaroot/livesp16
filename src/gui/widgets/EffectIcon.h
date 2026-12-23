// EffectIcon (07-ui-design/components/visuals.md "Icons" — Effects, 48 lpx variants; "ModuleCard" thumbnails;
// UID-400; UI-261): the effect icon family — NONE (⊘) and all 24 built-in effects plus EXT for any unknown extension
// without its own drawing — as the app's own line drawings on the 24 lpx grid (round caps, no fills except where
// noted). No vendor artwork: every icon is drawn from pro-audio vector geometry on the 24 lpx grid.
//
// v2: the drawing functions only; the TRACK MENU card thumbnail widget belongs to the screen that shows it.
//
// The drawings are data (IconPart lists below, in SVG path syntax: M L H V C Z, circles, discs, arcs). At start-up
// the family is flattened once into an icon atlas of draw primitives at 24, 40 and 48 lpx (the DrawList has rounded
// rectangles only, ui/theme/Glyphs.h): drawing an icon copies its cached primitives — no parsing, no trigonometry and
// no allocation per frame (SELECT FX opens ≤ 2 ms).
#pragma once

#include "gui/core/Widget.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace gui
{

struct IconPart
{
    enum class Kind : std::uint8_t
    {
        Path,
        Circle,
        Disc,
        Arc
    } kind;
    std::string_view d{};        // Path: absolute M L H V C Z commands on the 24 grid
    float cx = 0, cy = 0, r = 0; // Circle / Disc / Arc
    float a0 = 0, a1 = 0;        // Arc: start / end angle in degrees (0 = 3 o'clock, clockwise)
    float opacity = 1;
};

struct IconDef
{
    std::string_view id;
    std::span<const IconPart> parts;
};

std::span<const IconDef> effectIcons() noexcept;
const IconDef* findEffectIcon(std::string_view id) noexcept; // exact id, or null
// The icon id an effect draws with: the effect id when the family has it, else "ext" (NONE for an empty id or "none").
// v1 also asked the effect's UI spec for its own icon id; in v2 that id comes with the screen's data (FxChoice::icon).
std::string_view iconIdFor(std::string_view effectId) noexcept;
// Resolves an effect's icon id by checking `effectId` first (returning "none" for "none"), then `iconId`, else "ext"
// (or "none" when both inputs are empty).
std::string_view resolveEffectIconId(std::string_view effectId, std::string_view iconId = {}) noexcept;
// The published SVG of an icon (48 × 48, viewBox 0 0 24 24, stroke currentColor).
std::string effectIconSvg(const IconDef&);

class EffectIcon
{
public:
    // Draws icon `id` (unknown → EXT) with its 24-grid origin at (x, y), `size` lpx wide (24, 40 or 48 are cached;
    // other sizes fall back to the nearest cached size, scaled), in `ink` (part opacity multiplies its alpha).
    static void draw(DrawList&, std::string_view id, float x, float y, float size, std::uint32_t ink);
    static void warm(); // builds the atlas (start-up; draw() also builds it on first use)
    static std::size_t primitives(std::string_view id, float size); // cached primitive count (tests, bench)
};
} // namespace gui
