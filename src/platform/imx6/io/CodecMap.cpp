// The codec group's data and conversions (see CodecMap.h). Device-independent.
#include "platform/imx6/io/CodecMap.h"

#include "base/Compiler.h"
#include "platform/shared/audio/PcmFormat.h"

#include <algorithm>
#include <array>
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
namespace
{
inline std::int16_t toS16Dithered(float sample, float gain, TpdfDitherState& dither) noexcept
{
    if (sample == 0.0f || gain == 0.0f)
        return 0;
    const float x = sample * gain;
    const float clampedUnit = x > 1.0f ? 1.0f : (x < -1.0f ? -1.0f : x);
    const float s = clampedUnit * 32767.0f + dither.nextTpdf();
    const float clamped = s > 32767.0f ? 32767.0f : (s < -32767.0f ? -32767.0f : s);
    return static_cast<std::int16_t>(static_cast<int>(clamped + (clamped >= 0.0f ? 0.5f : -0.5f)));
}
} // namespace

#if CODECMAP_NEON
namespace
{
struct PackConstants
{
    float32x4_t gain;
    float32x4_t one;
    float32x4_t negOne;
    float32x4_t scale;
    float32x4_t negScale;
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
        vdupq_n_f32(-scale),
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

inline int32x4_t quantize4Dithered(float32x4_t src, float32x4_t dither4, const PackConstants& c) noexcept
{
    const uint32x4_t nonZero = vmvnq_u32(vceqq_f32(src, c.zero));
    float32x4_t v = vmulq_f32(src, c.gain);
    v = vmaxq_f32(v, c.negOne);
    v = vminq_f32(v, c.one);
    float32x4_t s = vaddq_f32(vmulq_f32(v, c.scale), dither4);
    s = vmaxq_f32(s, c.negScale);
    s = vminq_f32(s, c.scale);
    const float32x4_t round = vbslq_f32(vcgeq_f32(s, c.zero), c.half, c.negHalf);
    const int32x4_t q = vcvtq_s32_f32(vaddq_f32(s, round));
    return vandq_s32(q, vreinterpretq_s32_u32(nonZero));
}

inline void transposeStore8x4(const int16x4_t c0, const int16x4_t c1, const int16x4_t c2, const int16x4_t c3,
                               const int16x4_t c4, const int16x4_t c5, const int16x4_t c6, const int16x4_t c7,
                               std::int16_t* dst0, std::size_t frameStride) noexcept
{
    const int16x4x2_t p01 = vzip_s16(c0, c1);
    const int16x4x2_t p23 = vzip_s16(c2, c3);
    const int16x4x2_t p45 = vzip_s16(c4, c5);
    const int16x4x2_t p67 = vzip_s16(c6, c7);

    const int32x2x2_t q0123a = vzip_s32(vreinterpret_s32_s16(p01.val[0]), vreinterpret_s32_s16(p23.val[0]));
    const int32x2x2_t q0123b = vzip_s32(vreinterpret_s32_s16(p01.val[1]), vreinterpret_s32_s16(p23.val[1]));
    const int32x2x2_t q4567a = vzip_s32(vreinterpret_s32_s16(p45.val[0]), vreinterpret_s32_s16(p67.val[0]));
    const int32x2x2_t q4567b = vzip_s32(vreinterpret_s32_s16(p45.val[1]), vreinterpret_s32_s16(p67.val[1]));

    vst1q_s16(dst0 + 0 * frameStride,
              vcombine_s16(vreinterpret_s16_s32(q0123a.val[0]), vreinterpret_s16_s32(q4567a.val[0])));
    vst1q_s16(dst0 + 1 * frameStride,
              vcombine_s16(vreinterpret_s16_s32(q0123a.val[1]), vreinterpret_s16_s32(q4567a.val[1])));
    vst1q_s16(dst0 + 2 * frameStride,
              vcombine_s16(vreinterpret_s16_s32(q0123b.val[0]), vreinterpret_s16_s32(q4567b.val[0])));
    vst1q_s16(dst0 + 3 * frameStride,
              vcombine_s16(vreinterpret_s16_s32(q0123b.val[1]), vreinterpret_s16_s32(q4567b.val[1])));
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
             std::int16_t* out, TpdfDitherState* dither) noexcept
{
    constexpr int ch = boards::kMainPcmChannels;
    if (frames <= 0)
        return;
    if (gain == 0.0f)
        dither = nullptr;

    std::array<const float*, ch> slotSrc {};
    for (int p = 0; p < kTdmPairs; ++p)
    {
        const auto& mapping = map[static_cast<std::size_t>(p)];
        const auto lIdx = static_cast<std::size_t>(2 * p);
        const auto rIdx = static_cast<std::size_t>(2 * p + 1);
        if (mapping.left >= 0 && mapping.left < ch && lIdx < logical.size())
            slotSrc[static_cast<std::size_t>(mapping.left)] = logical[lIdx];
        if (mapping.right >= 0 && mapping.right < ch && rIdx < logical.size())
            slotSrc[static_cast<std::size_t>(mapping.right)] = logical[rIdx];
    }

    int i = 0;
    constexpr int kPrefetchFloatFrames = 16; // 64 bytes ahead (2 Cortex-A9 L1 lines)
#if CODECMAP_NEON
    const PackConstants c = makePackConstants(gain, 32767.0f);
    const int16x4_t zero16 = vdup_n_s16(0);
    for (; i <= frames - 4; i += 4)
    {
        std::array<int16x4_t, ch> cols {};
        for (int slot = 0; slot < ch; ++slot)
        {
            const float* src = slotSrc[static_cast<std::size_t>(slot)];
            if (src == nullptr)
            {
                cols[static_cast<std::size_t>(slot)] = zero16;
                continue;
            }
            if ((i & 7) == 0 && i + kPrefetchFloatFrames < frames)
                APP_PREFETCH_READ(src + i + kPrefetchFloatFrames);
            const float32x4_t x = vld1q_f32(src + i);
            if (dither == nullptr)
            {
                cols[static_cast<std::size_t>(slot)] = vqmovn_s32(quantize4(x, c));
            }
            else
            {
                const uint32x4_t nz = vmvnq_u32(vceqq_f32(x, c.zero));
                alignas(16) float d4[4] { // lint-ok: 16-byte NEON vector alignment
                    vgetq_lane_u32(nz, 0) ? dither->nextTpdf() : 0.0f,
                    vgetq_lane_u32(nz, 1) ? dither->nextTpdf() : 0.0f,
                    vgetq_lane_u32(nz, 2) ? dither->nextTpdf() : 0.0f,
                    vgetq_lane_u32(nz, 3) ? dither->nextTpdf() : 0.0f,
                };
                cols[static_cast<std::size_t>(slot)] = vqmovn_s32(quantize4Dithered(x, vld1q_f32(d4), c));
            }
        }
        std::int16_t* dstFrame = out + static_cast<std::size_t>(i) * ch;
        transposeStore8x4(cols[0], cols[1], cols[2], cols[3], cols[4], cols[5], cols[6], cols[7], dstFrame, ch);
        transposeStore8x4(cols[8], cols[9], cols[10], cols[11], cols[12], cols[13], cols[14], cols[15], dstFrame + 8,
                          ch);
    }
#endif
    for (; i < frames; ++i)
    {
        std::int16_t* frameOut = out + static_cast<std::size_t>(i) * ch;
        for (int slot = 0; slot < ch; ++slot)
        {
            const float* src = slotSrc[static_cast<std::size_t>(slot)];
            if (src == nullptr)
                frameOut[slot] = 0;
            else
            {
                if ((i & 7) == 0 && i + kPrefetchFloatFrames < frames)
                    APP_PREFETCH_READ(src + i + kPrefetchFloatFrames);
                if (dither != nullptr)
                    frameOut[slot] = toS16Dithered(src[i], gain, *dither);
                else
                    frameOut[slot] = shared::toS16(src[i] * gain);
            }
        }
    }
}

void packS24(const float* l, const float* r, int frames, float gain, std::int32_t* out) noexcept
{
    int i = 0;
    constexpr int kPrefetchFloatFrames = 16; // 64 bytes ahead (2 Cortex-A9 L1 lines)
#if CODECMAP_NEON
    const PackConstants c = makePackConstants(gain, 8388607.0f);
    for (; i <= frames - 4; i += 4)
    {
        if ((i & 7) == 0 && i + kPrefetchFloatFrames < frames)
        {
            if (l != nullptr)
                APP_PREFETCH_READ(l + i + kPrefetchFloatFrames);
            if (r != nullptr)
                APP_PREFETCH_READ(r + i + kPrefetchFloatFrames);
        }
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
        if ((i & 7) == 0 && i + kPrefetchFloatFrames < frames)
        {
            if (l != nullptr)
                APP_PREFETCH_READ(l + i + kPrefetchFloatFrames);
            if (r != nullptr)
                APP_PREFETCH_READ(r + i + kPrefetchFloatFrames);
        }
        out[2 * i] = l != nullptr ? shared::toS24(l[i] * gain) : 0;
        out[2 * i + 1] = r != nullptr ? shared::toS24(r[i] * gain) : 0;
    }
}

void unpackS24(const std::int32_t* in, int frames, float* l, float* r, float gain) noexcept
{
    int i = 0;
    constexpr int kPrefetchS24Frames = 8; // 64 bytes ahead (2 Cortex-A9 L1 lines of stereo S24)
#if CODECMAP_NEON
    const float32x4_t scale = vdupq_n_f32(gain * (1.0f / 8388608.0f));
    for (; i <= frames - 4; i += 4)
    {
        if ((i & 3) == 0 && i + kPrefetchS24Frames < frames)
            APP_PREFETCH_READ(in + 2 * (i + kPrefetchS24Frames));
        const int32x4x2_t paired = vld2q_s32(in + 2 * i);
        const int32x4_t ls = vshrq_n_s32(vshlq_n_s32(paired.val[0], 8), 8);
        const int32x4_t rs = vshrq_n_s32(vshlq_n_s32(paired.val[1], 8), 8);
        vst1q_f32(l + i, vmulq_f32(vcvtq_f32_s32(ls), scale));
        vst1q_f32(r + i, vmulq_f32(vcvtq_f32_s32(rs), scale));
    }
#endif
    for (; i < frames; ++i)
    {
        if ((i & 3) == 0 && i + kPrefetchS24Frames < frames)
            APP_PREFETCH_READ(in + 2 * (i + kPrefetchS24Frames));
        l[i] = shared::fromS24(in[2 * i]) * gain;
        r[i] = shared::fromS24(in[2 * i + 1]) * gain;
    }
}

unsigned hpCutoffDacCode(int value1023) noexcept
{
    const double x = static_cast<double>(std::clamp(value1023, 0, 1023)) / 1023.0;
    const auto code = static_cast<int>(kDacMin + (kDacMax - kDacMin) * x * x * x + 0.5);
    return static_cast<unsigned>(std::clamp(code, kDacMin, kDacMax));
}
} // namespace platform::imx6::io
