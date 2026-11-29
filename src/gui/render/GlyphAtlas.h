// Pre-rasterised glyphs for every token text style at one surface scale, packed into one 8-bit coverage atlas, shared
// by the software rasteriser (alpha blits) and the GLES2 backend (one GL_ALPHA texture, one draw call). No font work
// happens at run time: the atlases are built offline (resources/atlas/README.md) and layout is a table lookup per code
// point.
//
// The file format is v1's atlas cache (format 3): magic, format, endianness tag, provenance key, scale, size, the style
// metrics, per style the direct table (U+0020…U+017F) and the sorted symbol list (gui/render/Charset.h), the pixels and
// an FNV-1a checksum over everything before it. The atlases in resources/atlas were written by v1's builder (Inter
// and the DejaVu symbol subset of resources/fonts), so v2 draws v1's glyph bitmaps pixel for pixel.
// load() allocates (message thread); find/measure never do.
#pragma once

#include "gui/render/DrawList.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gui
{
class GlyphAtlas
{
public:
    struct Glyph
    {
        std::uint16_t x = 0, y = 0, w = 0, h = 0; // atlas rect (pixels)
        float left = 0;                           // bitmap left edge relative to the pen position
        float top = 0;                            // bitmap top relative to the baseline (negative = above)
        float advance = 0;                        // pen advance in surface pixels, tracking included
    };
    struct StyleMetrics
    {
        float ascent = 0, descent = 0, sizePx = 0;
        float xHeight = 0; // ink height of "x" in surface px (the primary face)
        // The alphabetic baseline below a text command's centre line: CSS dominant-baseline="middle" (the mockups,
        // DrawList.h) puts the baseline half the x-height below y. Every backend places text with this.
        float baselineBelowCentre() const noexcept { return xHeight * 0.5f; }
    };

    // Loads an atlas file written for `scale` (surface px per lpx); false (and the atlas unchanged) when the file is
    // missing, truncated, corrupt, of another format or for another scale.
    bool load(const std::string& path, float scale, std::string& error);
    // The same from bytes in memory; `name` is what errors and path() call them.
    bool loadBytes(std::span<const unsigned char> bytes, float scale, const std::string& name, std::string& error);
    // <dir>/<fileName(scale)>; when that file is missing, the copy built into the program for that scale (embedded()).
    bool loadFrom(std::string_view dir, float scale, std::string& error);
    // The atlas built into the program for `scale` (empty: none). The unit's build carries its 0.625 atlas, so it draws
    // text wherever it is started from (a boot menu runs it from a RAM disk, far from resources/).
    static std::span<const unsigned char> embedded(float scale) noexcept;
    static std::string fileName(float scale); // "atlas-inter-4.1-0.625.bin"
    // The scales resources/atlas carries, ascending.
    static constexpr float kScales[] = {0.625f, 1.0f};

    const Glyph* find(TextStyleId style, char32_t cp) const noexcept;
    const StyleMetrics& metrics(TextStyleId s) const noexcept { return metrics_[static_cast<std::size_t>(s)]; }
    float measure(TextStyleId style, std::string_view utf8) const noexcept; // surface pixels
    float scale() const noexcept { return scale_; }

    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    const std::uint8_t* pixels() const noexcept { return pixels_.data(); }
    bool loaded() const noexcept { return ! pixels_.empty(); }

    // Provenance, for logs and tests.
    std::uint64_t key() const noexcept { return key_; } // the builder's key (fonts, styles, scale, its version)
    std::size_t glyphCount() const noexcept;
    std::string describe() const; // "1024x512 inter-4.1 3573 glyphs, /path"

    // Code points every style carries in a direct table; Charset.h's symbols follow in a sorted list.
    static constexpr char32_t kDirectFirst = 0x20, kDirectLast = 0x17F;
    static constexpr std::string_view kFontSet = "inter-4.1";

private:
    struct StyleGlyphs
    {
        std::array<Glyph, kDirectLast - kDirectFirst + 1> direct{};
        std::vector<std::pair<char32_t, Glyph>> symbols; // sorted by code point
    };

    std::array<StyleGlyphs, static_cast<std::size_t>(TextStyleId::Count)> styles_{};
    std::array<StyleMetrics, static_cast<std::size_t>(TextStyleId::Count)> metrics_{};
    std::vector<std::uint8_t> pixels_;
    int width_ = 0, height_ = 0;
    float scale_ = 1;
    std::uint64_t key_ = 0;
    std::string path_;
};
} // namespace gui
