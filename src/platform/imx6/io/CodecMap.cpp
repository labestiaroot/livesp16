// The codec group's data and conversions (see CodecMap.h). Device-independent.
#include "platform/imx6/io/CodecMap.h"

#include "platform/shared/audio/PcmFormat.h"

#include <algorithm>
#include <charconv>
#include <cstring>

#if !defined(APP_SIMD_SCALAR) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
#include <arm_neon.h>
#define CODECMAP_NEON 1
#else
#define CODECMAP_NEON 0
#endif

namespace platform::imx6::io
{
#if CODECMAP_NEON
namespace
{
struct PackConstants
{
    float32x4_t gain;
    float32x4_t one;
    float32x4_t negOne;
    float32x4_t scale;
    float32x4_t zero;
    float32x4_t half;
    float32x4_t negHalf;
};

inline PackConstants makePackConstants(float gain, float scale) noexcept
{
    return {
        vdupq_n_f32(gain),
        vdupq_n_f32(1.0f),
        vdupq_n_f32(-1.0f),
        vdupq_n_f32(scale),
        vdupq_n_f32(0.0f),
        vdupq_n_f32(0.5f),
        vdupq_n_f32(-0.5f),
    };
}

inline int32x4_t quantize4(float32x4_t x, const PackConstants& c) noexcept
{
    float32x4_t v = vmulq_f32(x, c.gain);
    v = vmaxq_f32(v, c.negOne);
    v = vminq_f32(v, c.one);
    const float32x4_t s = vmulq_f32(v, c.scale);
    const float32x4_t round = vbslq_f32(vcgeq_f32(s, c.zero), c.half, c.negHalf);
    return vcvtq_s32_f32(vaddq_f32(s, round));
}
} // namespace
#endif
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
    if (frames <= 0)
        return;
    std::memset(out, 0, sizeof(std::int16_t) * static_cast<std::size_t>(frames * ch));
#if CODECMAP_NEON
    const PackConstants c = makePackConstants(gain, 32767.0f);
#endif
    for (int p = 0; p < kTdmPairs; ++p)
    {
        const auto& slot = map[static_cast<std::size_t>(p)];
        for (int side = 0; side < 2; ++side)
        {
            const auto idx = static_cast<std::size_t>(2 * p + side);
            const int dst = side == 0 ? slot.left : slot.right;
            const float* src = idx < logical.size() ? logical[idx] : nullptr;
            if (src == nullptr || dst < 0)
                continue;
            int i = 0;
#if CODECMAP_NEON
            for (; i <= frames - 4; i += 4)
            {
                const int16x4_t s16 = vqmovn_s32(quantize4(vld1q_f32(src + i), c));
                out[i * ch + dst] = vget_lane_s16(s16, 0);
                out[(i + 1) * ch + dst] = vget_lane_s16(s16, 1);
                out[(i + 2) * ch + dst] = vget_lane_s16(s16, 2);
                out[(i + 3) * ch + dst] = vget_lane_s16(s16, 3);
            }
#endif
            for (; i < frames; ++i)
                out[i * ch + dst] = shared::toS16(src[i] * gain);
        }
    }
}

void packS24(const float* l, const float* r, int frames, float gain, std::int32_t* out) noexcept
{
    int i = 0;
#if CODECMAP_NEON
    const PackConstants c = makePackConstants(gain, 8388607.0f);
    for (; i <= frames - 4; i += 4)
    {
        const int32x4_t lv = l != nullptr ? quantize4(vld1q_f32(l + i), c) : vdupq_n_s32(0);
        const int32x4_t rv = r != nullptr ? quantize4(vld1q_f32(r + i), c) : vdupq_n_s32(0);
        int32x4x2_t paired;
        paired.val[0] = lv;
        paired.val[1] = rv;
        vst2q_s32(out + 2 * i, paired);
    }
#endif
    for (; i < frames; ++i)
    {
        out[2 * i] = l != nullptr ? shared::toS24(l[i] * gain) : 0;
        out[2 * i + 1] = r != nullptr ? shared::toS24(r[i] * gain) : 0;
    }
}

void unpackS24(const std::int32_t* in, int frames, float gain, float* l, float* r) noexcept
{
    int i = 0;
#if CODECMAP_NEON
    const float32x4_t scale = vdupq_n_f32(gain * (1.0f / 8388608.0f));
    for (; i <= frames - 4; i += 4)
    {
        const int32x4x2_t paired = vld2q_s32(in + 2 * i);
        const int32x4_t ls = vshrq_n_s32(vshlq_n_s32(paired.val[0], 8), 8);
        const int32x4_t rs = vshrq_n_s32(vshlq_n_s32(paired.val[1], 8), 8);
        vst1q_f32(l + i, vmulq_f32(vcvtq_f32_s32(ls), scale));
        vst1q_f32(r + i, vmulq_f32(vcvtq_f32_s32(rs), scale));
    }
#endif
    for (; i < frames; ++i)
    {
        l[i] = shared::fromS24(in[2 * i]) * gain;
        r[i] = shared::fromS24(in[2 * i + 1]) * gain;
    }
}

void unpackS24(const std::int32_t* in, int frames, float* l, float* r) noexcept
{
    unpackS24(in, frames, 1.0f, l, r);
}

unsigned hpCutoffDacCode(int value1023) noexcept
{
    const double x = static_cast<double>(std::clamp(value1023, 0, 1023)) / 1023.0;
    const auto code = static_cast<int>(kDacMin + (kDacMax - kDacMin) * x * x * x + 0.5);
    return static_cast<unsigned>(std::clamp(code, kDacMin, kDacMax));
}
} // namespace platform::imx6::io
