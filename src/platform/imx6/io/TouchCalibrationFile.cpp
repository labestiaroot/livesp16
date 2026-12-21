// The saved touch calibration (see TouchCalibrationFile.h).
#include "platform/imx6/io/TouchCalibrationFile.h"

#include "platform/imx6/io/TouchDecoder.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <string>

namespace platform::imx6::io
{
namespace
{
constexpr std::string_view kHeader = "livesp16-touch-calibration 1\n";
}

std::string formatTouchCalibration(const hal::TouchCalibration& c)
{
    char line[192];
    std::snprintf(line, sizeof line, "%.9g %.9g %.9g %.9g %.9g %.9g\n", static_cast<double>(c.a),
                  static_cast<double>(c.b), static_cast<double>(c.c), static_cast<double>(c.d),
                  static_cast<double>(c.e), static_cast<double>(c.f));
    return std::string(kHeader) + line;
}

std::optional<hal::TouchCalibration> parseTouchCalibration(std::string_view text)
{
    if (! text.starts_with(kHeader))
        return std::nullopt;
    const std::string_view body = text.substr(kHeader.size());
    const char* p = body.data();
    const char* const end = body.data() + body.size();
    const auto isWs = [](char ch) noexcept { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; };
    float v[6];
    for (float& x : v)
    {
        while (p < end && isWs(*p))
            ++p;
        if (p == end)
            return std::nullopt;
        const auto [next, ec] = std::from_chars(p, end, x);
        if (ec != std::errc{} || next == p || ! std::isfinite(x))
            return std::nullopt;
        if (next < end && ! isWs(*next))
            return std::nullopt;
        p = next;
    }
    while (p < end && isWs(*p))
        ++p;
    if (p != end)
        return std::nullopt;
    const hal::TouchCalibration c {v[0], v[1], v[2], v[3], v[4], v[5]};
    if (std::fabs(c.a * c.e - c.b * c.d) < 1e-6f)
        return std::nullopt;
    const TouchContact rect;
    const double rx = (rect.minX + rect.maxX) / 2.0, ry = (rect.minY + rect.maxY) / 2.0;
    const double x = static_cast<double>(c.a) * rx + static_cast<double>(c.b) * ry + static_cast<double>(c.c);
    const double y = static_cast<double>(c.d) * rx + static_cast<double>(c.e) * ry + static_cast<double>(c.f);
    if (x < 0.0 || x >= 800.0 || y < 0.0 || y >= 480.0) // lint-ok: the unit's screen, not a count
        return std::nullopt;
    return c;
}
} // namespace platform::imx6::io
