// The GUI snapshot harness (plan §12.1: acceptance = v1's pixels per screen). tests/snapshot/v1/*.dl are v1's own
// frames (captured from v1 e971b41, the m1 snapshot fixture's demo data): this harness reads them back
// into a DrawList, renders them and v2's frame with the same soft renderer and offline atlas, and compares the pixels
// exactly. A failure writes <name>-v1.ppm, <name>-v2.ppm and <name>-diff.ppm into the build's artifacts folder.
#pragma once

#include "gui/render/DrawList.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace snapshot
{
struct Image
{
    int w = 0, h = 0;
    std::vector<std::uint32_t> px; // 0x00RRGGBB
};

struct Diff
{
    long differing = 0;
    int x0 = 0, y0 = 0, x1 = -1, y1 = -1; // bounding box of the differing pixels
    bool same() const noexcept { return differing == 0; }
    // Same below the status row (y ≥ 40): a UTILITY sub-page, whose breadcrumb now names its category
    // (UTILITY › MIDI › CHANNEL MAPPING) where v1's frame has UTILITY › CHANNEL MAPPING.
    bool sameBelowStatusRow() const noexcept { return differing == 0 || y1 < 40; }
    // Same below the context bar (y ≥ 136): ContextBar v2 (ADR-TWL-04, TWL-03.1) changed y 40..136 while keeping the
    // body and knob strip pixel-identical to v1.
    bool sameBelowContextBar() const noexcept { return differing == 0 || y1 < 136; }
};

// Reads tests/snapshot/v1/<name>.dl into `out` (cleared first). False (with a message) on a missing or bad file.
bool loadGolden(std::string_view name, gui::DrawList& out, std::string& error);
// Every golden's name (the file names without .dl), sorted.
std::vector<std::string> goldenNames();
// Renders a frame with the soft backend and the offline atlas at w × h (damage tracking off: a full frame).
Image render(const gui::DrawList& dl, int w = 1280, int h = 768);
// Pixel comparison; on a difference writes the artifacts for `name`.
Diff compare(const Image& v1, const Image& v2, std::string_view name);
void writePpm(const Image& img, const std::string& path);
// The DrawList in the golden text format (for a command-level diff against tests/snapshot/v1/<name>.dl).
void writeDl(const gui::DrawList& dl, const std::string& path);
// The canvas text metrics the shell measures with (the 1280 × 768 atlas, as v1's snapshot tests).
float measure(gui::TextStyleId style, std::string_view utf8);
} // namespace snapshot
