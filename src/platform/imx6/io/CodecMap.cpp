// The codec group's data and conversions (see CodecMap.h). Device-independent.
#include "platform/imx6/io/CodecMap.h"

#include "platform/shared/audio/PcmFormat.h"

#include <algorithm>
#include <charconv>
#include <cstring>

namespace platform::imx6::io
{
bool parseTdmMap(std::string_view text, boards::TdmMap& base) noexcept
{
    static constexpr std::string_view kNames[] = {"main", "out34", "out56", "out78"};
    auto map = base;
    while (! text.empty())
    {
        const auto comma = text.find(',');
        const auto field = text.substr(0, comma);
        text = comma == std::string_view::npos ? std::string_view {} : text.substr(comma + 1);
        if (field.empty())
            continue;
        const auto colon = field.find(':'), slash = field.find('/');
        if (colon == std::string_view::npos || slash == std::string_view::npos || slash < colon)
            return false;
        const auto name = field.substr(0, colon);
        int port = -1;
        for (int p = 0; p < kTdmPairs; ++p)
            if (name == kNames[p])
                port = p;
        int l = -1, r = -1;
        const auto ls = field.substr(colon + 1, slash - colon - 1), rs = field.substr(slash + 1);
        const auto lr = std::from_chars(ls.data(), ls.data() + ls.size(), l);
        const auto rr = std::from_chars(rs.data(), rs.data() + rs.size(), r);
        if (port < 0 || lr.ec != std::errc {} || lr.ptr != ls.data() + ls.size() || rr.ec != std::errc {} ||
            rr.ptr != rs.data() + rs.size() || l < 0 || r < 0 || l >= boards::kMainPcmChannels ||
            r >= boards::kMainPcmChannels)
            return false;
        map[static_cast<std::size_t>(port)].left = l;
        map[static_cast<std::size_t>(port)].right = r;
    }
    base = map;
    return true;
}

void packTdm(std::span<const float* const> logical, int frames, const boards::TdmMap& map, float gain,
             std::int16_t* out) noexcept
{
    constexpr int ch = boards::kMainPcmChannels;
    std::memset(out, 0, sizeof(std::int16_t) * static_cast<std::size_t>(frames * ch));
    for (int p = 0; p < kTdmPairs; ++p)
    {
        const auto& slot = map[static_cast<std::size_t>(p)];
        for (int side = 0; side < 2; ++side)
        {
            const auto c = static_cast<std::size_t>(2 * p + side);
            const int dst = side == 0 ? slot.left : slot.right;
            const float* src = c < logical.size() ? logical[c] : nullptr;
            if (src == nullptr || dst < 0)
                continue;
            for (int i = 0; i < frames; ++i)
                out[i * ch + dst] = shared::toS16(src[i] * gain);
        }
    }
}

void packS24(const float* l, const float* r, int frames, float gain, std::int32_t* out) noexcept
{
    for (int i = 0; i < frames; ++i)
    {
        out[2 * i] = l != nullptr ? shared::toS24(l[i] * gain) : 0;
        out[2 * i + 1] = r != nullptr ? shared::toS24(r[i] * gain) : 0;
    }
}

void unpackS24(const std::int32_t* in, int frames, float* l, float* r) noexcept
{
    for (int i = 0; i < frames; ++i)
    {
        l[i] = shared::fromS24(in[2 * i]);
        r[i] = shared::fromS24(in[2 * i + 1]);
    }
}

unsigned hpCutoffDacCode(int value1023) noexcept
{
    const double x = static_cast<double>(std::clamp(value1023, 0, 1023)) / 1023.0;
    const auto code = static_cast<int>(kDacMin + (kDacMax - kDacMin) * x * x * x + 0.5);
    return static_cast<unsigned>(std::clamp(code, kDacMin, kDacMax));
}
} // namespace platform::imx6::io
