#include "gui/render/GlyphAtlas.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace gui
{
namespace
{
constexpr std::uint32_t kFormat = 3; // v1's atlas cache format
constexpr char kMagic[8] = {'S', 'X', 'A', 'T', 'L', 'A', 'S', '\0'};
constexpr std::size_t kStyles = static_cast<std::size_t>(TextStyleId::Count);
static_assert(std::is_trivially_copyable_v<GlyphAtlas::Glyph> && sizeof(GlyphAtlas::Glyph) == 20);
static_assert(std::is_trivially_copyable_v<GlyphAtlas::StyleMetrics> && sizeof(GlyphAtlas::StyleMetrics) == 16); // lint-ok: struct size in bytes

// FNV-1a over 64-bit words (byte tail): the file checksum.
std::uint64_t fnv(const unsigned char* p, std::size_t n) noexcept
{
    std::uint64_t h = 0xcbf29ce484222325ull;
    constexpr std::uint64_t prime = 0x100000001b3ull;
    for (; n >= 8; n -= 8, p += 8)
    {
        std::uint64_t w;
        std::memcpy(&w, p, 8);
        h = (h ^ w) * prime;
    }
    for (; n > 0; --n, ++p)
        h = (h ^ *p) * prime;
    return h;
}

std::string scaleText(float scale)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.4g", static_cast<double>(scale));
    return buf;
}
} // namespace

std::string GlyphAtlas::fileName(float scale)
{
    return "atlas-" + std::string(kFontSet) + "-" + scaleText(scale) + ".bin";
}

bool GlyphAtlas::loadFrom(std::string_view dir, float scale, std::string& error)
{
    std::string d(dir);
    while (d.size() > 1 && d.back() == '/')
        d.pop_back();
    const std::string path = d + "/" + fileName(scale);
    if (std::FILE* f = std::fopen(path.c_str(), "rb"); f != nullptr)
    {
        std::fclose(f);
        return load(path, scale, error); // a file on disk wins over the built-in copy
    }
    if (const auto bytes = embedded(scale); ! bytes.empty())
        return loadBytes(bytes, scale, "(built in) " + fileName(scale), error);
    return error = "no atlas " + path, false;
}

bool GlyphAtlas::load(const std::string& path, float scale, std::string& error)
{
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr)
        return error = "no atlas " + path, false;
    std::vector<unsigned char> in;
    unsigned char buf[65536];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;)
        in.insert(in.end(), buf, buf + n);
    std::fclose(f);
    return loadBytes(in, scale, path, error);
}

bool GlyphAtlas::loadBytes(std::span<const unsigned char> in, float scale, const std::string& path, std::string& error)
{
    std::size_t at = 0;
    auto get = [&](void* p, std::size_t n)
    {
        if (at + n > in.size())
            return false;
        std::memcpy(p, in.data() + at, n);
        at += n;
        return true;
    };
    char magic[8];
    std::uint32_t format = 0, endian = 0;
    std::uint64_t key = 0;
    float fileScale = 0;
    std::int32_t w = 0, h = 0;
    if (in.size() < 8 + 8 + 8 || ! get(magic, 8) || std::memcmp(magic, kMagic, 8) != 0 || ! get(&format, 4) ||
        format != kFormat || ! get(&endian, 4) || endian != 0x01020304u)
        return error = "atlas " + path + ": not an atlas of this format", false;
    std::uint64_t stored = 0;
    std::memcpy(&stored, in.data() + in.size() - 8, 8);
    if (stored != fnv(in.data(), in.size() - 8))
        return error = "atlas " + path + ": checksum mismatch", false;
    if (! get(&key, 8) || ! get(&fileScale, 4) || fileScale != scale)
        return error = "atlas " + path + ": written for another scale", false;
    std::array<StyleMetrics, kStyles> metrics{};
    std::array<StyleGlyphs, kStyles> styles{};
    if (! get(&w, 4) || ! get(&h, 4) || w <= 0 || h <= 0 || w > 8192 || h > 8192 || ! get(metrics.data(), sizeof metrics))
        return error = "atlas " + path + ": truncated", false;
    for (auto& st : styles)
    {
        std::uint32_t n = 0;
        if (! get(st.direct.data(), sizeof st.direct) || ! get(&n, 4) || n > 4096)
            return error = "atlas " + path + ": truncated", false;
        st.symbols.resize(n);
        for (auto& [cp, g] : st.symbols)
        {
            std::uint32_t c = 0;
            if (! get(&c, 4) || ! get(&g, sizeof g))
                return error = "atlas " + path + ": truncated", false;
            cp = static_cast<char32_t>(c);
        }
        if (! std::is_sorted(st.symbols.begin(), st.symbols.end(),
                             [](const auto& a, const auto& b) { return a.first < b.first; }))
            return error = "atlas " + path + ": symbols not sorted", false;
    }
    const auto count = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (at + count + 8 != in.size())
        return error = "atlas " + path + ": size mismatch", false;
    // every glyph rect inside the atlas
    for (const auto& st : styles)
    {
        auto inside = [&](const Glyph& g) { return g.x + g.w <= w && g.y + g.h <= h; };
        if (! std::all_of(st.direct.begin(), st.direct.end(), inside) ||
            ! std::all_of(st.symbols.begin(), st.symbols.end(), [&](const auto& e) { return inside(e.second); }))
            return error = "atlas " + path + ": glyph outside the atlas", false;
    }
    pixels_.assign(in.begin() + static_cast<std::ptrdiff_t>(at), in.begin() + static_cast<std::ptrdiff_t>(at + count));
    styles_ = std::move(styles);
    metrics_ = metrics;
    width_ = w;
    height_ = h;
    scale_ = fileScale;
    key_ = key;
    path_ = path;
    return true;
}

const GlyphAtlas::Glyph* GlyphAtlas::find(TextStyleId style, char32_t cp) const noexcept
{
    const auto& st = styles_[static_cast<std::size_t>(style)];
    if (cp >= kDirectFirst && cp <= kDirectLast)
        return &st.direct[cp - kDirectFirst];
    const auto it = std::lower_bound(st.symbols.begin(), st.symbols.end(), cp,
                                     [](const auto& e, char32_t c) { return e.first < c; });
    if (it != st.symbols.end() && it->first == cp)
        return &it->second;
    return &st.direct['?' - kDirectFirst];
}

float GlyphAtlas::measure(TextStyleId style, std::string_view utf8) const noexcept
{
    float w = 0;
    for (std::size_t i = 0; i < utf8.size();)
        w += find(style, nextCodepoint(utf8, i))->advance;
    return w;
}

std::size_t GlyphAtlas::glyphCount() const noexcept
{
    std::size_t n = 0;
    for (const auto& st : styles_)
        n += st.direct.size() + st.symbols.size();
    return n;
}

std::string GlyphAtlas::describe() const
{
    char buf[96];
    std::snprintf(buf, sizeof buf, "%dx%d %s %zu glyphs", width_, height_, std::string(kFontSet).c_str(),
                  glyphCount());
    return std::string(buf) + ", " + path_;
}
} // namespace gui
