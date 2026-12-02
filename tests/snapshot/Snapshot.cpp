#include "snapshot/Snapshot.h"

#include "gui/render/OffscreenRenderer.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>

namespace snapshot
{
namespace
{
std::string goldenDir() { return std::string(APP_SOURCE_DIR) + "/tests/snapshot/v1"; }
std::string atlasDir() { return std::string(APP_SOURCE_DIR) + "/resources/atlas"; }

gui::render::OffscreenRenderer& offscreen(int w, int h)
{
    static std::map<std::pair<int, int>, std::unique_ptr<gui::render::OffscreenRenderer>> cache;
    auto& r = cache[{w, h}];
    if (! r)
    {
        r = std::make_unique<gui::render::OffscreenRenderer>();
        std::string error;
        if (! r->open(w, h, atlasDir(), error))
            std::fprintf(stderr, "snapshot: offscreen %dx%d: %s\n", w, h, error.c_str());
        r->setDamageTracking(false);
    }
    return *r;
}

} // namespace

void writePpm(const Image& img, const std::string& path)
{
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr)
        return;
    std::fprintf(f, "P6\n%d %d\n255\n", img.w, img.h);
    for (const auto p : img.px)
    {
        const unsigned char rgb[3] = {static_cast<unsigned char>(p >> 16), static_cast<unsigned char>(p >> 8),
                                      static_cast<unsigned char>(p)};
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

namespace
{
int hexNibble(char c) noexcept
{
    return c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1);
}
} // namespace

bool loadGolden(std::string_view name, gui::DrawList& out, std::string& error)
{
    out.clear();
    std::ifstream in(goldenDir() + "/" + std::string(name) + ".dl");
    if (! in)
    {
        error = "no golden " + std::string(name);
        return false;
    }
    std::string line, text;
    int n = 0;
    while (std::getline(in, line))
    {
        ++n;
        if (line.empty() || line[0] == '#')
            continue;
        std::istringstream s(line);
        char op = 0;
        s >> op;
        float x = 0, y = 0, w = 0, h = 0, radius = 0, width = 0;
        std::string argb;
        if (op == 'F')
        {
            s >> x >> y >> w >> h >> radius >> argb;
            out.fill({x, y, w, h}, static_cast<std::uint32_t>(std::strtoul(argb.c_str(), nullptr, 16)), radius);
        }
        else if (op == 'S')
        {
            s >> x >> y >> w >> h >> radius >> width >> argb;
            out.stroke({x, y, w, h}, static_cast<std::uint32_t>(std::strtoul(argb.c_str(), nullptr, 16)), width,
                       radius);
        }
        else if (op == 'T')
        {
            int align = 0, style = 0;
            std::string hex;
            s >> x >> y >> align >> style >> argb >> hex;
            text.clear();
            for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
                text.push_back(static_cast<char>(hexNibble(hex[i]) * 16 + hexNibble(hex[i + 1])));
            out.text(x, y, static_cast<gui::Align>(align), static_cast<gui::TextStyleId>(style),
                     static_cast<std::uint32_t>(std::strtoul(argb.c_str(), nullptr, 16)), text);
        }
        else
        {
            error = std::string(name) + ": bad line " + std::to_string(n);
            return false;
        }
        if (! s && op != 'T')
        {
            error = std::string(name) + ": short line " + std::to_string(n);
            return false;
        }
    }
    return true;
}

std::vector<std::string> goldenNames()
{
    std::vector<std::string> names;
    for (const auto& e : std::filesystem::directory_iterator(goldenDir()))
        if (e.path().extension() == ".dl")
            names.push_back(e.path().stem().string());
    std::sort(names.begin(), names.end());
    return names;
}

Image render(const gui::DrawList& dl, int w, int h)
{
    Image img;
    img.w = w;
    img.h = h;
    img.px = offscreen(w, h).draw(dl);
    for (auto& p : img.px)
        p &= 0x00ffffffu;
    return img;
}

Diff compare(const Image& a, const Image& b, std::string_view name)
{
    Diff d;
    if (a.w != b.w || a.h != b.h || a.px.size() != b.px.size())
    {
        d.differing = -1;
        return d;
    }
    d.x0 = a.w;
    d.y0 = a.h;
    Image diff = a;
    for (int y = 0; y < a.h; ++y)
        for (int x = 0; x < a.w; ++x)
        {
            const auto i = static_cast<std::size_t>(y * a.w + x);
            if (a.px[i] == b.px[i])
            {
                const auto p = a.px[i];
                const auto g = (((p >> 16) & 255) + ((p >> 8) & 255) + (p & 255)) / 12; // dim grey context
                diff.px[i] = (g << 16) | (g << 8) | g;
                continue;
            }
            ++d.differing;
            diff.px[i] = 0x00ff00ffu;
            d.x0 = std::min(d.x0, x);
            d.y0 = std::min(d.y0, y);
            d.x1 = std::max(d.x1, x);
            d.y1 = std::max(d.y1, y);
        }
    if (d.differing != 0)
    {
        const std::string base = std::string(APP_ARTIFACT_DIR) + "/" + std::string(name);
        writePpm(a, base + "-v1.ppm");
        writePpm(b, base + "-v2.ppm");
        writePpm(diff, base + "-diff.ppm");
    }
    return d;
}

void writeDl(const gui::DrawList& dl, const std::string& path)
{
    std::FILE* f = std::fopen(path.c_str(), "w");
    if (f == nullptr)
        return;
    std::fprintf(f, "# v2\n");
    for (const auto& c : dl.commands())
    {
        const auto& r = c.rect;
        switch (c.op)
        {
        case gui::DrawCmd::Op::Fill:
            std::fprintf(f, "F %.9g %.9g %.9g %.9g %.9g %08x\n", static_cast<double>(r.x), static_cast<double>(r.y),
                         static_cast<double>(r.w), static_cast<double>(r.h), static_cast<double>(c.radius), c.argb);
            break;
        case gui::DrawCmd::Op::Stroke:
            std::fprintf(f, "S %.9g %.9g %.9g %.9g %.9g %.9g %08x\n", static_cast<double>(r.x),
                         static_cast<double>(r.y), static_cast<double>(r.w), static_cast<double>(r.h),
                         static_cast<double>(c.radius), static_cast<double>(c.strokeWidth), c.argb);
            break;
        case gui::DrawCmd::Op::Text:
            std::fprintf(f, "T %.9g %.9g %d %d %08x ", static_cast<double>(r.x), static_cast<double>(r.y),
                         static_cast<int>(c.align), static_cast<int>(c.style), c.argb);
            for (const char ch : dl.textOf(c))
                std::fprintf(f, "%02x", static_cast<unsigned>(static_cast<unsigned char>(ch)));
            std::fprintf(f, "\n");
            break;
        case gui::DrawCmd::Op::Image: // pixels have no line in the text format: a comment marks where they were
            std::fprintf(f, "# image %.9g %.9g %.9g %.9g\n", static_cast<double>(r.x), static_cast<double>(r.y),
                         static_cast<double>(r.w), static_cast<double>(r.h));
            break;
        }
    }
    std::fclose(f);
}

float measure(gui::TextStyleId style, std::string_view utf8)
{
    static const auto m = offscreen(1280, 768).measure();
    return m(style, utf8);
}
} // namespace snapshot
