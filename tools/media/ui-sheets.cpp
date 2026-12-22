// Renders standalone 800x480 icon & glyph atlas sheets for UI visual audits:
//   - <out>/icon-effects-sheet.ppm  (all 15 EffectIcon definitions at 24 / 40 / 48 lpx)
//   - <out>/icon-glyphs-sheet.ppm   (all 25 glyph::Kind icons + GlyphAtlas charset & text styles)
//
//   sp16live-ui-sheet --out <folder> [--resources <folder>] [--size WxH]
#include "gui/render/Charset.h"
#include "gui/render/DrawList.h"
#include "gui/render/OffscreenRenderer.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/EffectIcon.h"

#include <array>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace
{
namespace fs = std::filesystem;
namespace tk = ::gui::tokens;
using gui::Align;
using gui::DrawList;
using gui::RectF;
using gui::TextStyleId;
using gui::glyph::Kind;

struct Options
{
    fs::path resources = "resources";
    fs::path out;
    int width = 800;
    int height = 480;
};

bool parse(int argc, char** argv, Options& o)
{
    for (int i = 1; i + 1 < argc; i += 2)
    {
        const std::string key = argv[i], value = argv[i + 1];
        if (key == "--resources")
            o.resources = value;
        else if (key == "--out")
            o.out = value;
        else if (key == "--size")
        {
            if (std::sscanf(value.c_str(), "%dx%d", &o.width, &o.height) != 2 || o.width <= 0 || o.height <= 0)
                return false;
        }
        else
            return false;
    }
    return ! o.out.empty();
}

bool writePpm(const fs::path& path, int w, int h, const std::vector<std::uint32_t>& px)
{
    if (static_cast<int>(px.size()) < w * h)
        return false;
    std::FILE* f = std::fopen(path.string().c_str(), "wb");
    if (f == nullptr)
        return false;
    std::fprintf(f, "P6\n%d %d\n255\n", w, h);
    std::vector<unsigned char> row(static_cast<std::size_t>(w) * 3);
    bool ok = true;
    for (int y = 0; y < h && ok; ++y)
    {
        for (int x = 0; x < w; ++x)
        {
            const std::uint32_t c =
                px[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
            row[static_cast<std::size_t>(x) * 3 + 0] = static_cast<unsigned char>(c >> 16);
            row[static_cast<std::size_t>(x) * 3 + 1] = static_cast<unsigned char>(c >> 8);
            row[static_cast<std::size_t>(x) * 3 + 2] = static_cast<unsigned char>(c);
        }
        ok = std::fwrite(row.data(), 1, row.size(), f) == row.size();
    }
    return std::fclose(f) == 0 && ok;
}

std::string encodeUtf8(char32_t cp)
{
    std::string out;
    if (cp < 0x80)
    {
        out.push_back(static_cast<char>(cp));
    }
    else if (cp < 0x800)
    {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    else if (cp < 0x10000)
    {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    else
    {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return out;
}

void drawEffectsSheet(DrawList& dl, const tk::Palette& p)
{
    dl.clear();
    dl.fill({0, 0, 1280, 768}, p.bg, 0);
    dl.fill({0, 0, 1280, 60}, p.surface1, 0);
    dl.fill({0, 60, 1280, 2}, p.border, 0);
    dl.text(24, 30, Align::Left, TextStyleId::Title, p.text1, "EFFECT ICONS — 15 definitions x 24 / 40 / 48 lpx");
    dl.text(1256, 30, Align::Right, TextStyleId::Label, p.accent, "icon-effects-sheet");

    const auto icons = gui::effectIcons();
    constexpr int cols = 5;
    constexpr float padX = 20.0f, padY = 76.0f, gap = 16.0f;
    constexpr float cardW = (1280.0f - 2.0f * padX - (cols - 1) * gap) / cols;
    constexpr float cardH = 212.0f;

    for (std::size_t i = 0; i < icons.size(); ++i)
    {
        const int row = static_cast<int>(i) / cols;
        const int col = static_cast<int>(i) % cols;
        const float x = padX + static_cast<float>(col) * (cardW + gap);
        const float y = padY + static_cast<float>(row) * (cardH + gap);
        dl.fill({x, y, cardW, cardH}, p.surface1, 2);
        dl.stroke({x, y, cardW, cardH}, p.border, 1.5f, 2);

        // Render 48, 40, and 24 lpx sizes side-by-side.
        const float iconY = y + 26.0f;
        gui::EffectIcon::draw(dl, icons[i].id, x + 28.0f, iconY, 48.0f, p.text1);
        gui::EffectIcon::draw(dl, icons[i].id, x + 98.0f, iconY + 4.0f, 40.0f, p.text1);
        gui::EffectIcon::draw(dl, icons[i].id, x + 162.0f, iconY + 12.0f, 24.0f, p.accent);

        dl.text(x + cardW * 0.5f, y + 126.0f, Align::Centre, TextStyleId::Label, p.text1, icons[i].id);
        dl.text(x + cardW * 0.5f, y + 156.0f, Align::Centre, TextStyleId::Caption, p.text2, "24  40  48 lpx");

        char partsBuf[32];
        std::snprintf(partsBuf, sizeof partsBuf, "%zu parts", icons[i].parts.size());
        dl.text(x + cardW * 0.5f, y + 184.0f, Align::Centre, TextStyleId::Caption, p.text3, partsBuf);
    }
}

void drawGlyphsSheet(DrawList& dl, const tk::Palette& p, const fs::path& atlasDir, int w, int h)
{
    struct KindEntry
    {
        Kind kind;
        std::string_view name;
    };
    static constexpr std::array<KindEntry, 25> kKinds{{
        {Kind::Close, "Close"},
        {Kind::Check, "Check"},
        {Kind::ChevronDown, "ChevronDown"},
        {Kind::Backspace, "Backspace"},
        {Kind::Return, "Return"},
        {Kind::Shift, "Shift"},
        {Kind::ArrowLeft, "ArrowLeft"},
        {Kind::ArrowRight, "ArrowRight"},
        {Kind::Lock, "Lock"},
        {Kind::Info, "Info"},
        {Kind::Caution, "Caution"},
        {Kind::Error, "Error"},
        {Kind::Usb, "Usb"},
        {Kind::Project, "Project"},
        {Kind::Back, "Back"},
        {Kind::Tracks, "Tracks"},
        {Kind::Mixer, "Mixer"},
        {Kind::Arranger, "Arranger"},
        {Kind::Utility, "Utility"},
        {Kind::Play, "Play"},
        {Kind::Sync, "Sync"},
        {Kind::Midi, "Midi"},
        {Kind::Pads, "Pads"},
        {Kind::Speaker, "Speaker"},
        {Kind::Display, "Display"},
    }};

    dl.clear();
    dl.fill({0, 0, 1280, 768}, p.bg, 0);
    dl.fill({0, 0, 1280, 56}, p.surface1, 0);
    dl.fill({0, 56, 1280, 2}, p.border, 0);
    dl.text(24, 28, Align::Left, TextStyleId::Title, p.text1, "GLYPH ATLAS — 25 glyph::Kind icons + atlas charset");
    dl.text(1256, 28, Align::Right, TextStyleId::Label, p.accent, "icon-glyphs-sheet");

    constexpr int cols = 5;
    constexpr float padX = 20.0f, padY = 68.0f, gapX = 14.0f, gapY = 10.0f;
    constexpr float cardW = (1280.0f - 2.0f * padX - (cols - 1) * gapX) / cols;
    constexpr float cardH = 74.0f;

    for (std::size_t i = 0; i < kKinds.size(); ++i)
    {
        const int row = static_cast<int>(i) / cols;
        const int col = static_cast<int>(i) % cols;
        const float x = padX + static_cast<float>(col) * (cardW + gapX);
        const float y = padY + static_cast<float>(row) * (cardH + gapY);
        dl.fill({x, y, cardW, cardH}, p.surface1, 2);
        dl.stroke({x, y, cardW, cardH}, p.border, 1.5f, 2);
        gui::glyph::draw(dl, kKinds[i].kind, x + 22.0f, y + 25.0f, 24.0f, p.accent);
        dl.text(x + 70.0f, y + cardH * 0.5f, Align::Left, TextStyleId::Label, p.text1, kKinds[i].name);
    }

    // Bottom panel: GlyphAtlas charset + every TextStyleId
    const float panelY = padY + 5.0f * (cardH + gapY) + 12.0f;
    const float panelH = 752.0f - panelY;
    dl.fill({padX, panelY, 1280.0f - 2.0f * padX, panelH}, p.surface1, 2);
    dl.stroke({padX, panelY, 1280.0f - 2.0f * padX, panelH}, p.border, 1.5f, 2);
    dl.text(padX + 16.0f, panelY + 24.0f, Align::Left, TextStyleId::Label, p.accent,
            "GLYPH ATLAS GLYPHS — charset + every text style");

    std::string ascii;
    for (char32_t cp = 0x20; cp <= 0x7E; ++cp)
        ascii.push_back(static_cast<char>(cp));
    dl.text(padX + 16.0f, panelY + 56.0f, Align::Left, TextStyleId::Body, p.text1, ascii);

    std::string latin;
    for (char32_t cp = 0xA0; cp <= 0xFF; ++cp)
        latin += encodeUtf8(cp);
    dl.text(padX + 16.0f, panelY + 88.0f, Align::Left, TextStyleId::Body, p.text2, latin);

    std::string symbols;
    for (const char32_t cp : gui::fonts::kSymbols)
    {
        symbols += encodeUtf8(cp);
        symbols.push_back(' ');
    }
    dl.text(padX + 16.0f, panelY + 120.0f, Align::Left, TextStyleId::Body, p.text1, symbols);

    struct StyleSample
    {
        TextStyleId id;
        std::string_view label;
    };
    static constexpr std::array<StyleSample, 9> kStyles{{
        {TextStyleId::Caption, "Caption"},
        {TextStyleId::Label, "Label"},
        {TextStyleId::Body, "Body"},
        {TextStyleId::BodyStrong, "BodyStrong"},
        {TextStyleId::Title, "Title"},
        {TextStyleId::ValueS, "ValueS"},
        {TextStyleId::Value, "Value"},
        {TextStyleId::ValueL, "ValueL"},
        {TextStyleId::Display, "Display"},
    }};
    float sx = padX + 16.0f;
    for (const auto& st : kStyles)
    {
        dl.text(sx, panelY + 170.0f, Align::Left, st.id, p.text1, st.label);
        sx += 132.0f;
    }

    char footer[256];
    std::snprintf(footer, sizeof footer, "%s  ·  soft rasteriser  ·  %d x %d", atlasDir.string().c_str(), w, h);
    dl.text(1280.0f - padX - 16.0f, panelY + panelH - 18.0f, Align::Right, TextStyleId::Caption, p.text3, footer);
}
} // namespace

int main(int argc, char** argv)
{
    Options o;
    if (! parse(argc, argv, o))
    {
        std::fputs("usage: sp16live-ui-sheet --out <folder> [--resources <folder>] [--size WxH]\n", stderr);
        return 2;
    }

    fs::create_directories(o.out);
    const fs::path atlasDir = o.resources / "atlas";

    gui::render::OffscreenRenderer renderer;
    std::string error;
    if (! renderer.open(o.width, o.height, atlasDir.string(), error))
    {
        std::fprintf(stderr, "ui-sheet: %s\n", error.c_str());
        return 1;
    }
    renderer.setDamageTracking(false);
    gui::EffectIcon::warm();

    const auto& p = gui::theme::palette(true);
    DrawList dl;
    dl.reserve(4096, 16384);

    drawEffectsSheet(dl, p);
    const auto fxPx = renderer.draw(dl);
    const auto fxPath = o.out / "icon-effects-sheet.ppm";
    if (! writePpm(fxPath, o.width, o.height, fxPx))
    {
        std::fprintf(stderr, "ui-sheet: failed writing %s\n", fxPath.string().c_str());
        return 1;
    }
    std::printf("ui-sheet: wrote %s (%dx%d)\n", fxPath.string().c_str(), o.width, o.height);

    drawGlyphsSheet(dl, p, atlasDir, o.width, o.height);
    const auto glyphPx = renderer.draw(dl);
    const auto glyphPath = o.out / "icon-glyphs-sheet.ppm";
    if (! writePpm(glyphPath, o.width, o.height, glyphPx))
    {
        std::fprintf(stderr, "ui-sheet: failed writing %s\n", glyphPath.string().c_str());
        return 1;
    }
    std::printf("ui-sheet: wrote %s (%dx%d)\n", glyphPath.string().c_str(), o.width, o.height);
    return 0;
}
