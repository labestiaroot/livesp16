#include "gui/widgets/EffectIcon.h"

#include "gui/theme/Theme.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace gui
{
namespace
{
using K = IconPart::Kind;

// --- the family (24 distinct built-in FX icons + ext fallback on 24 lpx grid) ---------------------------------------
// 1. none: slashed circle
constexpr IconPart kNone[] = {{K::Circle, {}, 12, 12, 9}, {K::Path, "M 5.6 18.4 L 18.4 5.6"}};
// 2. autoFilter: resonant low-pass curve + lower envelope/LFO modulation wave + modulation dot
constexpr IconPart kAutoFilter[] = {
    {K::Path, "M 2 9 H 9.5 C 12 9 13 4.5 14.5 6 C 16 7.5 17 12.5 21.5 13.5"},
    {K::Path,
     "M 2 18.5 C 4.5 15 7 15 9.5 18.5 C 12 22 14.5 22 17 18.5 C 18.8 15.8 20.4 15.8 22 18.5",
     {},
     0,
     0,
     0,
     0,
     0.65f},
    {K::Disc, {}, 14.5f, 6.2f, 1.6f}};
// 3. chorus: three overlapping detuned voice circles
constexpr IconPart kChorus[] = {
    {K::Circle, {}, 8, 12, 5.5}, {K::Circle, {}, 12, 12, 5.5, 0, 0, 0.7f}, {K::Circle, {}, 16, 12, 5.5, 0, 0, 0.45f}};
// 4. compressor: input/output transfer axes + soft-knee compression curve + threshold disc
constexpr IconPart kCompressor[] = {{K::Path, "M 3 3 V 21 H 21", {}, 0, 0, 0, 0, 0.4f},
                                    {K::Path, "M 3.5 20.5 L 11.5 12.5 C 13.5 10.5 16.5 9.2 21 8.5"},
                                    {K::Disc, {}, 11.5f, 12.5f, 1.75f}};
// 5. distortion: hard-clipped sine peaks against upper/lower clip rails
constexpr IconPart kDistortion[] = {
    {K::Path, "M 2 6.5 H 22 M 2 17.5 H 22", {}, 0, 0, 0, 0, 0.38f},
    {K::Path, "M 2 12 C 2.8 8.2 4.2 6.5 6 6.5 H 9.5 C 10.8 6.5 11.3 9.5 12 12 C 12.7 14.5 13.2 17.5 14.5 17.5 H 18 "
              "C 19.8 17.5 21.2 15.8 22 12"}};
// 6. ducker: vertical sidechain trigger line + sharp ducking dip and exponential recovery curve
constexpr IconPart kDucker[] = {{K::Path, "M 7 3 V 21", {}, 0, 0, 0, 0, 0.4f},
                                {K::Path, "M 2 6 H 7 L 8 18 C 11 17 15 9 22 6"}};
// 7. flanger: three swept jet-comb curves
constexpr IconPart kFlanger[] = {{K::Path, "M 2 20 C 8 20 13 12 22 9"},
                                 {K::Path, "M 2 15.5 C 8 15.5 13 8 22 5.5", {}, 0, 0, 0, 0, 0.65f},
                                 {K::Path, "M 2 11 C 8 11 13 4.5 22 2.5", {}, 0, 0, 0, 0, 0.35f}};
// 8. gainTest: precision calibration +/- dB scale with center reference tick and triangular level pointer
constexpr IconPart kGainTest[] = {
    {K::Path, "M 6 3.5 V 20.5 M 3.5 5.5 H 8.5 M 3.5 18.5 H 8.5", {}, 0, 0, 0, 0, 0.45f},
    {K::Path, "M 2.5 12 H 10.5"},
    {K::Path, "M 16.5 5.5 H 20.5 M 18.5 3.5 V 7.5 M 16.5 18.5 H 20.5", {}, 0, 0, 0, 0, 0.7f},
    {K::Path, "M 13 12 L 20.5 9 V 15 Z"}};
// 9. delay: three fading repeat circles (mono/insert delay)
constexpr IconPart kDelay[] = {{K::Circle, {}, 6.5, 12, 4.5},
                               {K::Circle, {}, 13.5, 12, 3.5, 0, 0, 0.6f},
                               {K::Circle, {}, 19.5, 12, 2.5, 0, 0, 0.35f}};
// 10. delayBus: stereo ping-pong echo with center axis and alternating fading circles above/below
constexpr IconPart kDelayBus[] = {{K::Path, "M 2 12 H 22", {}, 0, 0, 0, 0, 0.38f},
                                  {K::Path, "M 8.2 9.4 L 10.8 14.8 M 14.3 14.8 L 17.2 9.2", {}, 0, 0, 0, 0, 0.45f},
                                  {K::Circle, {}, 6.0f, 7.0f, 3.2f},
                                  {K::Circle, {}, 12.5f, 17.0f, 2.6f, 0, 0, 0.68f},
                                  {K::Circle, {}, 18.5f, 7.5f, 2.0f, 0, 0, 0.42f}};
// 11. lofi: stepped sample-and-hold staircase wave
constexpr IconPart kLofi[] = {{K::Path, "M 2 13 H 5 V 8 H 8 V 5.5 H 11 V 10 H 14 V 17.5 H 17 V 14 H 20 V 10 H 22"}};
// 12. masterLimiter: bold horizontal brickwall ceiling bar + steep 1:1 ramp hitting hard flat ceiling limit
constexpr IconPart kMasterLimiter[] = {{K::Path, "M 3 7.5 V 21 H 21", {}, 0, 0, 0, 0, 0.35f},
                                       {K::Path, "M 3 3.5 H 21 V 5.5 H 3 Z"},
                                       {K::Path, "M 3.5 20.5 L 12 8.5 H 21"}};
// 13. multiDelay: rhythmic beat-grid baseline with 4 staggered multi-tap vertical stems and tap dots
constexpr IconPart kMultiDelay[] = {{K::Path, "M 2 20 H 22", {}, 0, 0, 0, 0, 0.4f},
                                    {K::Path, "M 5 20 V 5.5"},
                                    {K::Disc, {}, 5.0f, 5.5f, 1.75f},
                                    {K::Path, "M 9.8 20 V 10.5", {}, 0, 0, 0, 0, 0.82f},
                                    {K::Disc, {}, 9.8f, 10.5f, 1.65f, 0, 0, 0.82f},
                                    {K::Path, "M 14.5 20 V 7.5", {}, 0, 0, 0, 0, 0.65f},
                                    {K::Disc, {}, 14.5f, 7.5f, 1.55f, 0, 0, 0.65f},
                                    {K::Path, "M 19.2 20 V 14", {}, 0, 0, 0, 0, 0.45f},
                                    {K::Disc, {}, 19.2f, 14.0f, 1.45f, 0, 0, 0.45f}};
// 14. filter: low-pass resonant filter slope over baseline
constexpr IconPart kFilter[] = {{K::Path, "M 2 9 H 11 C 13.5 9 14.5 6.5 16 8 C 17.5 9.5 18.5 16 21.5 20"},
                                {K::Path, "M 2 21 H 22", {}, 0, 0, 0, 0, 0.4f}};
// 15. multiReverb: wide multi-chamber reflection cloud (impulse line + 2 stacked arcs + fading dot matrix tail)
constexpr IconPart kMultiReverb[] = {{K::Path, "M 3.5 5 V 19"},
                                     {K::Arc, {}, 3.5f, 8.5f, 6.0f, -45.0f, 45.0f, 0.85f},
                                     {K::Arc, {}, 3.5f, 15.5f, 6.0f, -45.0f, 45.0f, 0.85f},
                                     {K::Disc, {}, 13.5f, 6.5f, 1.3f, 0, 0, 0.75f},
                                     {K::Disc, {}, 13.5f, 12.0f, 1.3f, 0, 0, 0.75f},
                                     {K::Disc, {}, 13.5f, 17.5f, 1.3f, 0, 0, 0.75f},
                                     {K::Disc, {}, 17.3f, 9.2f, 1.15f, 0, 0, 0.55f},
                                     {K::Disc, {}, 17.3f, 14.8f, 1.15f, 0, 0, 0.55f},
                                     {K::Disc, {}, 20.8f, 6.5f, 1.0f, 0, 0, 0.38f},
                                     {K::Disc, {}, 20.8f, 12.0f, 1.0f, 0, 0, 0.38f},
                                     {K::Disc, {}, 20.8f, 17.5f, 1.0f, 0, 0, 0.38f}};
// 16. eq2: two-band response over 0 dB line with 2 handle discs
constexpr IconPart kEq2[] = {{K::Path, "M 2 14 C 5 14 6 8.5 8.5 8.5 C 11 8.5 11 14 13 14 C 16 14 17 6.5 22 6.5"},
                             {K::Path, "M 2 20.5 H 22", {}, 0, 0, 0, 0, 0.4f},
                             {K::Disc, {}, 8.5f, 8.5f, 1.65f},
                             {K::Disc, {}, 19.0f, 6.5f, 1.65f}};
// 17. phaser: sweeping notch comb curve
constexpr IconPart kPhaser[] = {
    {K::Path, "M 2 6 H 3.5 C 5 6 5 19 6.5 19 C 8 19 8 6 9.5 6 H 10.5 C 12 6 12 16 13.5 16 C 15 16 15 6 16.5 6 "
              "H 17.5 C 19 6 19 12.5 20 12.5 C 21 12.5 21 6 22 6"}};
// 18. plugin: modular rack frame with 3 mini vertical fader tracks and staggered slider knobs
constexpr IconPart kPlugin[] = {{K::Path, "M 2.5 3.5 H 21.5 V 20.5 H 2.5 Z", {}, 0, 0, 0, 0, 0.7f},
                                {K::Path, "M 7 6.5 V 17.5 M 12 6.5 V 17.5 M 17 6.5 V 17.5", {}, 0, 0, 0, 0, 0.45f},
                                {K::Path, "M 5.5 9 H 8.5 M 10.5 14.5 H 13.5 M 15.5 10.5 H 18.5"}};
// 19. reverb: impulse disc + 3 concentric spreading arcs
constexpr IconPart kReverb[] = {{K::Disc, {}, 4.5, 12, 1.75},
                                {K::Arc, {}, 4.5, 12, 6, -48, 48, 0.9f},
                                {K::Arc, {}, 4.5, 12, 11, -45, 45, 0.6f},
                                {K::Arc, {}, 4.5, 12, 16, -40, 40, 0.35f}};
// 20. saturator: smooth S-shaped tanh transfer curve inside subtle axes + warm harmonic glow arc
constexpr IconPart kSaturator[] = {{K::Path, "M 3 12 H 21 M 12 4 V 20", {}, 0, 0, 0, 0, 0.35f},
                                   {K::Path, "M 3 17.5 C 8 17.5 9.5 14.5 12 12 C 14.5 9.5 16 6.5 21 6.5"},
                                   {K::Arc, {}, 17.0f, 11.5f, 8.0f, -125.0f, -65.0f, 0.55f}};
// 21. studioComp: console VU gain-reduction meter arc + deflected needle + lower threshold bar
constexpr IconPart kStudioComp[] = {{K::Arc, {}, 12.0f, 16.5f, 10.0f, -148.0f, -32.0f, 0.8f},
                                    {K::Path, "M 12 4.2 V 6.5", {}, 0, 0, 0, 0, 0.55f},
                                    {K::Path, "M 12 16.5 L 7.5 8.2"},
                                    {K::Disc, {}, 12.0f, 16.5f, 1.55f},
                                    {K::Path, "M 3 20.5 H 21", {}, 0, 0, 0, 0, 0.4f},
                                    {K::Path, "M 3 20.5 H 13.5"}};
// 22. studioEq: 3-band console EQ with low-cut slope, low shelf, mid bell, high shelf, and 3 band discs
constexpr IconPart kStudioEq[] = {{K::Path, "M 2 14 H 22", {}, 0, 0, 0, 0, 0.38f},
                                  {K::Path, "M 2 20.5 C 3.2 14 4.5 9.5 6.5 9.5 C 9 9.5 10 17.5 12.5 17.5 "
                                            "C 15 17.5 16 7.5 18.5 7.5 H 22"},
                                  {K::Disc, {}, 6.5f, 9.5f, 1.55f},
                                  {K::Disc, {}, 12.5f, 17.5f, 1.55f},
                                  {K::Disc, {}, 18.5f, 7.5f, 1.55f}};
// 23. utility: stereo phase diamond vectorscope with L/R horizontal width arrows and center dot
constexpr IconPart kUtility[] = {{K::Path, "M 12 4.5 L 17 12 L 12 19.5 L 7 12 Z", {}, 0, 0, 0, 0, 0.55f},
                                 {K::Path, "M 2 12 H 7.5 M 4.5 9.5 L 2 12 L 4.5 14.5"},
                                 {K::Path, "M 16.5 12 H 22 M 19.5 9.5 L 22 12 L 19.5 14.5"},
                                 {K::Disc, {}, 12.0f, 12.0f, 1.75f}};
// 24. vpitch: dual crossfaded sawtooth splice waveform
constexpr IconPart kVpitch[] = {
    {K::Path, "M 2 19 L 9.5 6 V 19 L 17 6 V 19 L 22 10.5"},
    {K::Path, "M 2 12.5 L 5.75 6 V 19 L 13.25 6 V 19 L 20.75 6 V 19", {}, 0, 0, 0, 0, 0.35f}};
// 25. ext: fallback box + plus for future unknown extensions
constexpr IconPart kExt[] = {{K::Path, "M 4 4 H 20 V 20 H 4 Z"}, {K::Path, "M 12 8 V 16 M 8 12 H 16"}};

constexpr IconDef kIcons[] = {{"none", kNone},
                              {"autoFilter", kAutoFilter},
                              {"chorus", kChorus},
                              {"compressor", kCompressor},
                              {"distortion", kDistortion},
                              {"ducker", kDucker},
                              {"flanger", kFlanger},
                              {"gainTest", kGainTest},
                              {"delay", kDelay},
                              {"delayBus", kDelayBus},
                              {"lofi", kLofi},
                              {"masterLimiter", kMasterLimiter},
                              {"multiDelay", kMultiDelay},
                              {"filter", kFilter},
                              {"multiReverb", kMultiReverb},
                              {"eq2", kEq2},
                              {"phaser", kPhaser},
                              {"plugin", kPlugin},
                              {"reverb", kReverb},
                              {"saturator", kSaturator},
                              {"studioComp", kStudioComp},
                              {"studioEq", kStudioEq},
                              {"utility", kUtility},
                              {"vpitch", kVpitch},
                              {"ext", kExt}};

// --- flattening into primitives
// ---------------------------------------------------------------------------------------
struct Prim
{
    bool stroke;
    RectF r; // relative to the icon origin
    float radius, width, alpha;
};

struct Atlas
{
    static constexpr float sizes[] = {24, 40, 48};
    std::vector<Prim> prims;
    // [icon][size] → [begin, end)
    std::vector<std::array<std::pair<std::uint32_t, std::uint32_t>, 3>> ranges;
};

float strokeWidth(float size) noexcept
{
    return std::max(2.0f, 1.4f * size / 24.0f); // 2 lpx at 24, 2.8 lpx at 48
}

struct Flattener
{
    std::vector<Prim>& out;
    float k, w, alpha;

    void dot(float x, float y) { out.push_back({false, {x - w / 2, y - w / 2, w, w}, w / 2, 0, alpha}); }
    void line(float x1, float y1, float x2, float y2)
    {
        x1 *= k, y1 *= k, x2 *= k, y2 *= k;
        const float dx = x2 - x1, dy = y2 - y1, h = w / 2;
        if (std::abs(dx) < 1e-3f || std::abs(dy) < 1e-3f)
        {
            out.push_back(
                {false, {std::min(x1, x2) - h, std::min(y1, y2) - h, std::abs(dx) + w, std::abs(dy) + w}, h, 0, alpha});
            return;
        }
        const float pitch = std::max(0.75f, w * 0.35f);
        const int n = std::max(1, static_cast<int>(std::ceil(std::sqrt(dx * dx + dy * dy) / pitch)));
        for (int i = 1; i <= n; ++i) // the first point is the previous segment's last
        {
            const float t = static_cast<float>(i) / static_cast<float>(n);
            dot(x1 + dx * t, y1 + dy * t);
        }
    }
    void path(std::string_view d)
    {
        float cx = 0, cy = 0, sx = 0, sy = 0;
        char cmd = 'M';
        std::size_t i = 0;
        auto skip = [&]
        {
            while (i < d.size() && (d[i] == ' ' || d[i] == ','))
                ++i;
        };
        auto number = [&]
        {
            skip();
            char buf[24];
            std::size_t n = 0;
            while (i < d.size() && n < sizeof buf - 1 &&
                   (std::isdigit(static_cast<unsigned char>(d[i])) || d[i] == '.' || d[i] == '-'))
                buf[n++] = d[i++];
            buf[n] = 0;
            return std::strtof(buf, nullptr);
        };
        while (true)
        {
            skip();
            if (i >= d.size())
                break;
            if (std::isalpha(static_cast<unsigned char>(d[i])))
                cmd = d[i++];
            switch (cmd)
            {
            case 'M':
                cx = sx = number();
                cy = sy = number();
                dot(cx * k, cy * k); // round cap at the start
                cmd = 'L';
                break;
            case 'L':
            {
                const float x = number(), y = number();
                line(cx, cy, x, y);
                cx = x, cy = y;
                break;
            }
            case 'H':
            {
                const float x = number();
                line(cx, cy, x, cy);
                cx = x;
                break;
            }
            case 'V':
            {
                const float y = number();
                line(cx, cy, cx, y);
                cy = y;
                break;
            }
            case 'C':
            {
                const float x1 = number(), y1 = number(), x2 = number(), y2 = number(), x = number(), y = number();
                constexpr int kSeg = 12;
                float px = cx, py = cy;
                for (int s = 1; s <= kSeg; ++s)
                {
                    const float t = static_cast<float>(s) / kSeg, u = 1 - t;
                    const float qx = u * u * u * cx + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * x;
                    const float qy = u * u * u * cy + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * y;
                    line(px, py, qx, qy);
                    px = qx, py = qy;
                }
                cx = x, cy = y;
                break;
            }
            case 'Z':
            case 'z':
                line(cx, cy, sx, sy);
                cx = sx, cy = sy;
                break;
            default:
                return; // unsupported command: stop (the SVG test catches it)
            }
        }
    }
    void part(const IconPart& p)
    {
        alpha = p.opacity;
        switch (p.kind)
        {
        case K::Path:
            path(p.d);
            break;
        case K::Circle:
            out.push_back({true, {(p.cx - p.r) * k, (p.cy - p.r) * k, 2 * p.r * k, 2 * p.r * k}, p.r * k, w, alpha});
            break;
        case K::Disc:
            out.push_back({false, {(p.cx - p.r) * k, (p.cy - p.r) * k, 2 * p.r * k, 2 * p.r * k}, p.r * k, 0, alpha});
            break;
        case K::Arc:
        {
            constexpr float rad = 3.14159265f / 180.0f;
            const float len = std::abs(p.a1 - p.a0) * rad * p.r * k;
            const int n = std::max(2, static_cast<int>(std::ceil(len / std::max(0.75f, w * 0.35f))));
            for (int s = 0; s <= n; ++s)
            {
                const float a = (p.a0 + (p.a1 - p.a0) * static_cast<float>(s) / static_cast<float>(n)) * rad;
                dot((p.cx + p.r * std::cos(a)) * k, (p.cy + p.r * std::sin(a)) * k);
            }
            break;
        }
        }
    }
};

Atlas& atlas()
{
    static Atlas a = []
    {
        Atlas at;
        at.prims.reserve(16384);
        for (const auto& icon : kIcons)
        {
            std::array<std::pair<std::uint32_t, std::uint32_t>, 3> r{};
            for (std::size_t s = 0; s < 3; ++s)
            {
                const float size = Atlas::sizes[s];
                const auto begin = static_cast<std::uint32_t>(at.prims.size());
                Flattener f{at.prims, size / 24.0f, strokeWidth(size), 1};
                for (const auto& p : icon.parts)
                    f.part(p);
                r[s] = {begin, static_cast<std::uint32_t>(at.prims.size())};
            }
            at.ranges.push_back(r);
        }
        return at;
    }();
    return a;
}

std::size_t indexOf(std::string_view id) noexcept
{
    for (std::size_t i = 0; i < std::size(kIcons); ++i)
        if (kIcons[i].id == id)
            return i;
    return std::size(kIcons) - 1; // ext
}

std::size_t sizeIndex(float size) noexcept
{
    return size <= 32 ? 0 : (size <= 44 ? 1 : 2);
}

void appendNumber(std::string& s, float v)
{
    char buf[24];
    std::snprintf(buf, sizeof buf, "%g", static_cast<double>(v));
    s += buf;
}
} // namespace

std::span<const IconDef> effectIcons() noexcept
{
    return kIcons;
}

const IconDef* findEffectIcon(std::string_view id) noexcept
{
    for (const auto& i : kIcons)
        if (i.id == id)
            return &i;
    return nullptr;
}

std::string_view iconIdFor(std::string_view effectId) noexcept
{
    if (effectId.empty() || effectId == "none")
        return "none";
    if (const auto* def = findEffectIcon(effectId))
        return def->id;
    return "ext";
}

std::string_view resolveEffectIconId(std::string_view effectId, std::string_view iconId) noexcept
{
    if (effectId == "none")
        return "none";
    if (const auto* def = findEffectIcon(effectId))
        return def->id;
    if (const auto* def = findEffectIcon(iconId))
        return def->id;
    if (effectId.empty() && iconId.empty())
        return "none";
    return "ext";
}

std::string effectIconSvg(const IconDef& icon)
{
    std::string s = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"48\" height=\"48\" viewBox=\"0 0 24 24\" "
                    "fill=\"none\" stroke=\"currentColor\" stroke-width=\"1.4\" stroke-linecap=\"round\" "
                    "stroke-linejoin=\"round\">\n";
    s += "  <title>";
    s += icon.id;
    s += "</title>\n";
    for (const auto& p : icon.parts)
    {
        std::string opacity;
        if (p.opacity < 1)
        {
            opacity = " opacity=\"";
            appendNumber(opacity, p.opacity);
            opacity += "\"";
        }
        switch (p.kind)
        {
        case K::Path:
            s += "  <path d=\"";
            s += p.d;
            s += "\"" + opacity + "/>\n";
            break;
        case K::Circle:
        case K::Disc:
            s += "  <circle cx=\"";
            appendNumber(s, p.cx);
            s += "\" cy=\"";
            appendNumber(s, p.cy);
            s += "\" r=\"";
            appendNumber(s, p.r);
            s += p.kind == K::Disc ? "\" fill=\"currentColor\" stroke=\"none\"" : "\"";
            s += opacity + "/>\n";
            break;
        case K::Arc:
        {
            constexpr double rad = 3.14159265358979 / 180.0;
            const auto cx = static_cast<double>(p.cx), cy = static_cast<double>(p.cy), r = static_cast<double>(p.r);
            const double a0 = static_cast<double>(p.a0) * rad, a1 = static_cast<double>(p.a1) * rad;
            char buf[160];
            std::snprintf(buf, sizeof buf, "  <path d=\"M %.2f %.2f A %g %g 0 0 1 %.2f %.2f\"%s/>\n",
                          cx + r * std::cos(a0), cy + r * std::sin(a0), r, r, cx + r * std::cos(a1),
                          cy + r * std::sin(a1), opacity.c_str());
            s += buf;
            break;
        }
        }
    }
    s += "</svg>\n";
    return s;
}

void EffectIcon::warm()
{
    (void)atlas();
}

std::size_t EffectIcon::primitives(std::string_view id, float size)
{
    const auto& r = atlas().ranges[indexOf(id)][sizeIndex(size)];
    return r.second - r.first;
}

void EffectIcon::draw(DrawList& dl, std::string_view id, float x, float y, float size, std::uint32_t ink)
{
    const auto& a = atlas();
    const auto si = sizeIndex(size);
    const auto [begin, end] = a.ranges[indexOf(id)][si];
    const float scale = size / Atlas::sizes[si];
    const bool exact = std::abs(scale - 1) < 1e-4f;
    for (auto i = begin; i < end; ++i)
    {
        const auto& p = a.prims[i];
        const auto c = p.alpha < 1 ? theme::withOpacity(ink, p.alpha) : ink;
        const RectF r = exact ? RectF{x + p.r.x, y + p.r.y, p.r.w, p.r.h}
                              : RectF{x + p.r.x * scale, y + p.r.y * scale, p.r.w * scale, p.r.h * scale};
        if (p.stroke)
            dl.stroke(r, c, p.width * (exact ? 1 : scale), p.radius * (exact ? 1 : scale));
        else
            dl.fill(r, c, p.radius * (exact ? 1 : scale));
    }
}
} // namespace gui
