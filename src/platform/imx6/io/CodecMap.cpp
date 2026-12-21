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
// One 32-bit TDM word (SSOT-10): × gain, unit clamp, 0x1p31f scale, round-half-away, clamped to ±0x7fffffff.
// 2147483520 is the largest float below 2^31, so the cast cannot overflow and the word stays inside
// [−0x7fffffff, +0x7fffffff]. NaN → 0. Bit-exact with quantize4TdmWord below.
inline std::int32_t toTdmWord(float sample, float gain) noexcept
{
    if (sample != sample)
        return 0; // NaN → 0
    float v = sample * gain;
    v = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
    float s = v * 2147483648.0f; // 0x1p31f
    s = s > 2147483520.0f ? 2147483520.0f : (s < -2147483520.0f ? -2147483520.0f : s);
    return static_cast<std::int32_t>(s + (s >= 0.0f ? 0.5f : -0.5f));
}

// Dithered variant: TPDF at the word's LSB, non-zero samples only — zero and NaN samples stay bit-exact 0 and
// consume no dither (matching the NEON path).
inline std::int32_t toTdmWordDithered(float sample, float gain, TpdfDitherState& dither) noexcept
{
    if (sample == 0.0f || gain == 0.0f || sample != sample)
        return 0;
    float v = sample * gain;
    v = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
    float s = v * 2147483648.0f + dither.nextTpdf();
    s = s > 2147483520.0f ? 2147483520.0f : (s < -2147483520.0f ? -2147483520.0f : s);
    return static_cast<std::int32_t>(s + (s >= 0.0f ? 0.5f : -0.5f));
}

// One PHONES S24 word (SSOT-10): × gain, unit clamp, 0x1p23f scale, round-half-away, clamped to
// [−8388608, +8388607] (the +0.5 rounds up to 8388608 at most; the int clamp brings it back), NaN → 0.
inline std::int32_t toPhonesWord(float sample, float gain) noexcept
{
    if (sample != sample)
        return 0; // NaN → 0
    float v = sample * gain;
    v = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
    float s = v * 8388608.0f; // 0x1p23f
    s = s + (s >= 0.0f ? 0.5f : -0.5f);
    const int w = static_cast<int>(s); // |s| ≤ 8388608: the cast cannot overflow
    return w > 8388607 ? 8388607 : (w < -8388608 ? -8388608 : w);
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
    float32x4_t wordScale;  // 0x1p31f, the 32-bit TDM word scale (SSOT-10)
    float32x4_t wordClamp;  // ±2147483520, the largest float below 2^31
    float32x4_t negWordClamp;
    float32x4_t s24Scale; // 0x1p23f, the phones S24 scale
    int32x4_t s24Max;     // phones S24 clamp [−8388608, +8388607]
    int32x4_t s24Min;
};

inline PackConstants makePackConstants(float gain, float scale = 0.0f) noexcept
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
        vdupq_n_f32(2147483648.0f),
        vdupq_n_f32(2147483520.0f),
        vdupq_n_f32(-2147483520.0f),
        vdupq_n_f32(8388608.0f),
        vdupq_n_s32(8388607),
        vdupq_n_s32(-8388608),
    };
}

// softClipDacUnit over four lanes (the `softClip` pack paths): shapes the DAC-domain product x·gain, so the
// caller quantizes the result with a unity-gain PackConstants (bit-exact: v·1.0f == v). The all-lanes-in-knee
// case (the 99.9% common case) is the exact fast path with zero overhead — the same single multiply the raw
// path performs; only a lane that is non-finite or past the 0.95f knee pays the scalar softClipDacUnit. vmaxq
// propagation carries +Inf (and NaN) past the guard, so a poisoned lane always reaches the shaping loop, and
// the quantizers zero NaN lanes either way (raw-path parity).
inline float32x4_t softClip4DacUnit(float32x4_t x, float gain) noexcept
{
    constexpr float kKneeF = 0.95f; // softClipDacUnit's knee (CodecMap.h)
    const float32x4_t v = vmulq_f32(x, vdupq_n_f32(gain));
    const float32x4_t a = vabsq_f32(v);
    const float32x2_t a2 = vmax_f32(vget_low_f32(a), vget_high_f32(a));
    if (vget_lane_f32(vpmax_f32(a2, a2), 0) <= kKneeF) [[likely]]
        return v; // every lane finite within the knee: bit-exact pass-through, no shaping
    alignas(16) float v4[4] {}; // lint-ok: 16-byte NEON vector alignment
    vst1q_f32(v4, v);
    for (int k = 0; k < 4; ++k)
        if (! (std::isfinite(v4[k]) && std::fabs(v4[k]) <= kKneeF)) // only the offending lanes pay the tanh
            v4[k] = softClipDacUnit(v4[k]);
    return vld1q_f32(v4);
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

// One 32-bit TDM word per lane (SSOT-10): NaN lanes are zeroed before the gain, the ±2147483520 clamp keeps
// vcvt out of overflow, round-half-away matches toTdmWord bit for bit.
inline int32x4_t quantize4TdmWord(float32x4_t x, const PackConstants& c) noexcept
{
    const uint32x4_t notNan = vceqq_f32(x, x);
    float32x4_t v = vmulq_f32(vbslq_f32(notNan, x, c.zero), c.gain);
    v = vmaxq_f32(v, c.negOne);
    v = vminq_f32(v, c.one);
    float32x4_t s = vmulq_f32(v, c.wordScale);
    s = vmaxq_f32(s, c.negWordClamp);
    s = vminq_f32(s, c.wordClamp);
    const float32x4_t round = vbslq_f32(vcgeq_f32(s, c.zero), c.half, c.negHalf);
    return vcvtq_s32_f32(vaddq_f32(s, round));
}

// Dither lanes only where the source sample is non-zero and not NaN: parity with toTdmWordDithered, which
// consumes no dither state for those samples either.
inline float32x4_t loadTdmDither4(float32x4_t x, TpdfDitherState& dither, const PackConstants& c) noexcept
{
    const uint32x4_t live = vandq_u32(vmvnq_u32(vceqq_f32(x, c.zero)), vceqq_f32(x, x));
    alignas(16) float d4[4] { // lint-ok: 16-byte NEON vector alignment
        vgetq_lane_u32(live, 0) ? dither.nextTpdf() : 0.0f,
        vgetq_lane_u32(live, 1) ? dither.nextTpdf() : 0.0f,
        vgetq_lane_u32(live, 2) ? dither.nextTpdf() : 0.0f,
        vgetq_lane_u32(live, 3) ? dither.nextTpdf() : 0.0f,
    };
    return vld1q_f32(d4);
}

inline int32x4_t quantize4TdmWordDithered(float32x4_t src, float32x4_t dither4, const PackConstants& c) noexcept
{
    const uint32x4_t nonZero = vmvnq_u32(vceqq_f32(src, c.zero));
    const uint32x4_t notNan = vceqq_f32(src, src);
    float32x4_t v = vmulq_f32(vbslq_f32(notNan, src, c.zero), c.gain);
    v = vmaxq_f32(v, c.negOne);
    v = vminq_f32(v, c.one);
    float32x4_t s = vaddq_f32(vmulq_f32(v, c.wordScale), dither4);
    s = vmaxq_f32(s, c.negWordClamp);
    s = vminq_f32(s, c.wordClamp);
    const float32x4_t round = vbslq_f32(vcgeq_f32(s, c.zero), c.half, c.negHalf);
    const int32x4_t q = vcvtq_s32_f32(vaddq_f32(s, round));
    return vandq_s32(q, vreinterpretq_s32_u32(vandq_u32(nonZero, notNan)));
}

// One PHONES S24 word per lane (SSOT-10): |s ± 0.5| ≤ 8388608 so vcvt never saturates, the int clamp lands on
// [−8388608, +8388607], NaN lanes → 0. Bit-exact with toPhonesWord.
inline int32x4_t quantize4PhonesWord(float32x4_t x, const PackConstants& c) noexcept
{
    const uint32x4_t notNan = vceqq_f32(x, x);
    float32x4_t v = vmulq_f32(vbslq_f32(notNan, x, c.zero), c.gain);
    v = vmaxq_f32(v, c.negOne);
    v = vminq_f32(v, c.one);
    const float32x4_t s = vmulq_f32(v, c.s24Scale);
    const float32x4_t round = vbslq_f32(vcgeq_f32(s, c.zero), c.half, c.negHalf);
    const int32x4_t q = vcvtq_s32_f32(vaddq_f32(s, round));
    return vminq_s32(vmaxq_s32(q, c.s24Min), c.s24Max);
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
             std::int16_t* out, TpdfDitherState* dither, bool softClip) noexcept
{
    constexpr int ch = boards::kMainPcmChannels;
    if (frames <= 0 || out == nullptr)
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
    // softClip folds the gain into the shaper (softClip4DacUnit returns the DAC-domain product), so the
    // quantizers below run at unity gain — v·1.0f is bit-exact, and false keeps the raw × gain path untouched.
    const PackConstants c = makePackConstants(softClip ? 1.0f : gain);
    for (; i <= frames - 4; i += 4)
    {
        std::array<int16x4_t, ch> cols {}; // value-initialized: a free slot stays 0 unless a low half lands there
        for (int slot = 0; slot < ch; ++slot)
        {
            const float* src = slotSrc[static_cast<std::size_t>(slot)];
            if (src == nullptr)
                continue;
            if ((i & 7) == 0 && i + kPrefetchFloatFrames < frames)
                APP_PREFETCH_READ(src + i + kPrefetchFloatFrames);
            float32x4_t x = vld1q_f32(src + i);
            if (softClip) // DAC-domain shaping before quantization (CodecMap.h softClipDacUnit)
                x = softClip4DacUnit(x, gain);
            const int32x4_t word = dither == nullptr ? quantize4TdmWord(x, c)
                                                     : quantize4TdmWordDithered(x, loadTdmDither4(x, *dither, c), c);
            cols[static_cast<std::size_t>(slot)] = vqmovn_s32(vshrq_n_s32(word, 16)); // high half
            if ((slot & 1) == 0 && slot + 1 < ch && slotSrc[static_cast<std::size_t>(slot + 1)] == nullptr)
                cols[static_cast<std::size_t>(slot + 1)] = vmovn_s32(word); // low half (truncated 16 bits)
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
            {
                // slot − 1's word already stored its low half here: keep it, zero only a free slot
                if (! ((slot & 1) != 0 && slotSrc[static_cast<std::size_t>(slot - 1)] != nullptr))
                    frameOut[slot] = 0;
                continue;
            }
            if ((i & 7) == 0 && i + kPrefetchFloatFrames < frames)
                APP_PREFETCH_READ(src + i + kPrefetchFloatFrames);
            float s = src[i];
            float g = gain;
            if (softClip)
            {
                s = softClipDacUnit(s * g); // DAC domain: shape before quantization, fold the gain in
                g = 1.0f;
            }
            const std::int32_t word = dither != nullptr ? toTdmWordDithered(s, g, *dither) : toTdmWord(s, g);
            frameOut[slot] = static_cast<std::int16_t>(word >> 16); // high half
            if ((slot & 1) == 0 && slot + 1 < ch && slotSrc[static_cast<std::size_t>(slot + 1)] == nullptr)
                frameOut[slot + 1] = static_cast<std::int16_t>(word); // low half
        }
    }
}

void packS24(const float* l, const float* r, int frames, float gain, std::int32_t* out) noexcept
{
    if (frames <= 0 || out == nullptr)
        return;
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
    if (frames <= 0 || in == nullptr || l == nullptr || r == nullptr)
        return;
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

void PhonesOutput::reset() noexcept
{
    history_.fill(0);
    cursor_ = 0;
}

void PhonesOutput::pack(const float* left, const float* right, int frames, float gain, std::int32_t* out,
                        bool softClip) noexcept
{
    if (frames <= 0 || out == nullptr)
        return;
    int i = 0;
    constexpr int kPrefetchFloatFrames = 16; // 64 bytes ahead (2 Cortex-A9 L1 lines)
#if CODECMAP_NEON
    // Four frames per pass while four history slots remain contiguous; the scalar tail covers the wrap and the
    // last frames — both paths are bit-exact, so chunked callers see one continuous 64-frame delay.
    // softClip folds the gain into the shaper, so the quantizer below runs at unity gain (raw path untouched).
    const PackConstants c = makePackConstants(softClip ? 1.0f : gain);
    for (; i <= frames - 4 && cursor_ + 4u <= static_cast<unsigned>(kDelayFrames); i += 4)
    {
        if ((i & 7) == 0 && i + kPrefetchFloatFrames < frames)
        {
            if (left != nullptr)
                APP_PREFETCH_READ(left + i + kPrefetchFloatFrames);
            if (right != nullptr)
                APP_PREFETCH_READ(right + i + kPrefetchFloatFrames);
        }
        float32x4_t lx = left != nullptr ? vld1q_f32(left + i) : c.zero;
        float32x4_t rx = right != nullptr ? vld1q_f32(right + i) : c.zero;
        if (softClip) // DAC-domain shaping before quantization (CodecMap.h softClipDacUnit)
        {
            lx = softClip4DacUnit(lx, gain);
            rx = softClip4DacUnit(rx, gain);
        }
        const std::size_t at = 2 * static_cast<std::size_t>(cursor_);
        // emit the delayed frames first, then overwrite them: out[i] = input[i − 64]
        vst1q_s32(out + 2 * i, vld1q_s32(history_.data() + at));
        vst1q_s32(out + 2 * i + 4, vld1q_s32(history_.data() + at + 4));
        int32x4x2_t lr;
        lr.val[0] = quantize4PhonesWord(lx, c);
        lr.val[1] = quantize4PhonesWord(rx, c);
        vst2q_s32(history_.data() + at, lr);
        cursor_ = (cursor_ + 4u) & static_cast<unsigned>(kDelayFrames - 1);
    }
#endif
    for (; i < frames; ++i)
    {
        if ((i & 7) == 0 && i + kPrefetchFloatFrames < frames)
        {
            if (left != nullptr)
                APP_PREFETCH_READ(left + i + kPrefetchFloatFrames);
            if (right != nullptr)
                APP_PREFETCH_READ(right + i + kPrefetchFloatFrames);
        }
        float g = gain;
        float sl = left != nullptr ? left[i] : 0.0f;
        float sr = right != nullptr ? right[i] : 0.0f;
        if (softClip)
        {
            sl = softClipDacUnit(sl * g); // DAC domain: shape before quantization, fold the gain in
            sr = softClipDacUnit(sr * g);
            g = 1.0f;
        }
        const std::int32_t wl = toPhonesWord(sl, g);
        const std::int32_t wr = toPhonesWord(sr, g);
        const std::size_t at = 2 * static_cast<std::size_t>(cursor_);
        out[2 * i] = history_[at];
        out[2 * i + 1] = history_[at + 1];
        history_[at] = wl;
        history_[at + 1] = wr;
        cursor_ = (cursor_ + 1u) & static_cast<unsigned>(kDelayFrames - 1);
    }
}

unsigned hpCutoffDacCode(int value1023) noexcept
{
    const double x = static_cast<double>(std::clamp(value1023, 0, 1023)) / 1023.0;
    const auto code = static_cast<int>(kDacMin + (kDacMax - kDacMin) * x * x * x + 0.5);
    return static_cast<unsigned>(std::clamp(code, kDacMin, kDacMax));
}
} // namespace platform::imx6::io
