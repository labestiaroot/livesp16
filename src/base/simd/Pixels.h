// The software rasteriser's two pixel loops, one source per architecture (NEON on ARM, SSE2 on x86-64, plain integers
// elsewhere or with APP_SIMD_SCALAR). Integer maths only, so every backend gives identical pixels
// (tests/unit/base/test_pixels.cpp checks each kernel against its scalar reference).
//
// Pixels are 0x00RRGGBB; every written pixel has a zero top byte.
//   blendPixel: one pixel toward src with weight a256 in 0..256 (256 − a256 for the destination), two channels per
//               multiply: (s·a + d·(256 − a)) >> 8 per channel, never above 255·256, so no carry between channels
//   blendSpan:  n pixels toward the constant colour `rgb` with weight a256 in 1..255
//   maskBlit:   n pixels toward `rgb` with the per-pixel weight of an 8-bit coverage mask times `alpha` (0..255):
//               a = round(cov·alpha / 255) as (cov·alpha + 127) / 255, then a += a >> 7 (255 → 256); cov 0 leaves the
//               destination untouched
// Ported from v1 ui/render/simd/Blend (NEON kernels and scalar references unchanged; SSE2 added).
#pragma once

#include "base/simd/F32x4.h" // the backend selection (APP_SIMD_NEON / APP_SIMD_SSE2 / APP_SIMD_PLAIN)

#include <cstdint>
#include <cstring>

namespace base::simd
{
inline std::uint32_t blendPixel(std::uint32_t dst, std::uint32_t src, std::uint32_t a256) noexcept
{
    const std::uint32_t inv = 256 - a256;
    const std::uint32_t rb = (((src & 0xFF00FFu) * a256 + (dst & 0xFF00FFu) * inv) >> 8) & 0xFF00FFu;
    const std::uint32_t g = (((src & 0x00FF00u) * a256 + (dst & 0x00FF00u) * inv) >> 8) & 0x00FF00u;
    return rb | g;
}

inline void blendSpanScalar(std::uint32_t* dst, int n, std::uint32_t rgb, std::uint32_t a256) noexcept
{
    for (int i = 0; i < n; ++i)
        dst[i] = blendPixel(dst[i], rgb, a256);
}

inline void maskBlitScalar(std::uint32_t* dst, const std::uint8_t* cov, int n, std::uint32_t rgb,
                           std::uint32_t alpha) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        const std::uint32_t c = cov[i];
        if (c == 0)
            continue;
        std::uint32_t a = (c * alpha + 127) / 255;
        a += a >> 7; // 255 → 256
        dst[i] = a >= 256 ? rgb : blendPixel(dst[i], rgb, a);
    }
}

#if APP_SIMD_NEON
// Per channel in 16-bit lanes: (s·a + d·(256 − a)) >> 8 never exceeds 255·256, the value the scalar two-channel form
// computes, so the results are bit-exact. The top byte is masked to zero like the scalar output.
inline void blendSpan(std::uint32_t* dst, int n, std::uint32_t rgb, std::uint32_t a256) noexcept
{
    const uint8x16_t s8 = vreinterpretq_u8_u32(vdupq_n_u32(rgb));
    const uint16x8_t sa = vmulq_n_u16(vmovl_u8(vget_low_u8(s8)), static_cast<std::uint16_t>(a256));
    const auto inv = static_cast<std::uint16_t>(256 - a256);
    const uint32x4_t rgbMask = vdupq_n_u32(0x00FFFFFFu);
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const uint8x16_t d = vreinterpretq_u8_u32(vld1q_u32(dst + i));
        const uint16x8_t lo = vmlaq_n_u16(sa, vmovl_u8(vget_low_u8(d)), inv);
        const uint16x8_t hi = vmlaq_n_u16(sa, vmovl_u8(vget_high_u8(d)), inv);
        const uint8x16_t r = vcombine_u8(vshrn_n_u16(lo, 8), vshrn_n_u16(hi, 8));
        vst1q_u32(dst + i, vandq_u32(vreinterpretq_u32_u8(r), rgbMask));
    }
    for (; i < n; ++i)
        dst[i] = blendPixel(dst[i], rgb, a256);
}

// Eight pixels per step; steps whose eight coverage bytes are all zero (most of a glyph box) cost one load and a test.
inline void maskBlit(std::uint32_t* dst, const std::uint8_t* cov, int n, std::uint32_t rgb,
                     std::uint32_t alpha) noexcept
{
    const uint8x16_t s8 = vreinterpretq_u8_u32(vdupq_n_u32(rgb));
    const uint16x8_t s16 = vmovl_u8(vget_low_u8(s8)); // two pixels' channels
    const uint16x8_t k127 = vdupq_n_u16(127), k1 = vdupq_n_u16(1), k256 = vdupq_n_u16(256);
    const uint32x4_t rgbMask = vdupq_n_u32(0x00FFFFFFu);
    int i = 0;
    for (; i + 8 <= n; i += 8)
    {
        const uint8x8_t c8 = vld1_u8(cov + i);
        if (vget_lane_u64(vreinterpret_u64_u8(c8), 0) == 0)
            continue;
        uint16x8_t t = vmlaq_n_u16(k127, vmovl_u8(c8), static_cast<std::uint16_t>(alpha)); // cov·alpha + 127
        t = vshrq_n_u16(vaddq_u16(vaddq_u16(t, k1), vshrq_n_u16(t, 8)), 8);                // exact / 255 below 65536
        const uint16x8_t a = vaddq_u16(t, vshrq_n_u16(t, 7));                              // 255 → 256
        const uint16x8_t inv = vsubq_u16(k256, a);
        const uint8x8_t zero8 = vceq_u8(c8, vdup_n_u8(0)); // lanes to keep unchanged
        for (int q = 0; q < 2; ++q)                        // 4 pixels per half
        {
            const uint16x4_t aq = q == 0 ? vget_low_u16(a) : vget_high_u16(a);
            const uint16x4_t iq = q == 0 ? vget_low_u16(inv) : vget_high_u16(inv);
            const uint16x4x2_t az = vzip_u16(aq, aq); // a0 a0 a1 a1 | a2 a2 a3 a3
            const uint16x4x2_t iz = vzip_u16(iq, iq);
            const uint16x4x2_t a01 = vzip_u16(az.val[0], az.val[0]); // a0 ×4 | a1 ×4
            const uint16x4x2_t a23 = vzip_u16(az.val[1], az.val[1]);
            const uint16x4x2_t i01 = vzip_u16(iz.val[0], iz.val[0]);
            const uint16x4x2_t i23 = vzip_u16(iz.val[1], iz.val[1]);
            std::uint32_t* p = dst + i + 4 * q;
            const uint32x4_t old = vld1q_u32(p);
            const uint8x16_t d = vreinterpretq_u8_u32(old);
            uint16x8_t lo = vmulq_u16(s16, vcombine_u16(a01.val[0], a01.val[1]));
            lo = vmlaq_u16(lo, vmovl_u8(vget_low_u8(d)), vcombine_u16(i01.val[0], i01.val[1]));
            uint16x8_t hi = vmulq_u16(s16, vcombine_u16(a23.val[0], a23.val[1]));
            hi = vmlaq_u16(hi, vmovl_u8(vget_high_u8(d)), vcombine_u16(i23.val[0], i23.val[1]));
            const uint32x4_t blended =
                vandq_u32(vreinterpretq_u32_u8(vcombine_u8(vshrn_n_u16(lo, 8), vshrn_n_u16(hi, 8))), rgbMask);
            // keep mask per pixel: widen the 4 zero-coverage bytes of this half to 32-bit lanes
            const uint8x8_t zq = q == 0 ? zero8 : vext_u8(zero8, zero8, 4);
            const uint16x4_t z16 = vget_low_u16(vmovl_u8(zq));
            const uint32x4_t keep = vtstq_u32(vmovl_u16(z16), vdupq_n_u32(0xFFu));
            vst1q_u32(p, vbslq_u32(keep, old, blended));
        }
    }
    maskBlitScalar(dst + i, cov + i, n - i, rgb, alpha);
}
#elif APP_SIMD_SSE2
// The NEON kernels' arithmetic in SSE2 16-bit lanes (two pixels per register).
inline void blendSpan(std::uint32_t* dst, int n, std::uint32_t rgb, std::uint32_t a256) noexcept
{
    const __m128i zero = _mm_setzero_si128();
    const __m128i s16 = _mm_unpacklo_epi8(_mm_set1_epi32(static_cast<int>(rgb)), zero);
    const __m128i sa = _mm_mullo_epi16(s16, _mm_set1_epi16(static_cast<short>(a256)));
    const __m128i inv = _mm_set1_epi16(static_cast<short>(256 - a256));
    const __m128i rgbMask = _mm_set1_epi32(0x00FFFFFF);
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i));
        const __m128i lo = _mm_srli_epi16(_mm_add_epi16(sa, _mm_mullo_epi16(_mm_unpacklo_epi8(d, zero), inv)), 8);
        const __m128i hi = _mm_srli_epi16(_mm_add_epi16(sa, _mm_mullo_epi16(_mm_unpackhi_epi8(d, zero), inv)), 8);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), _mm_and_si128(_mm_packus_epi16(lo, hi), rgbMask));
    }
    for (; i < n; ++i)
        dst[i] = blendPixel(dst[i], rgb, a256);
}

// Four pixels per step; a step whose four coverage bytes are all zero costs one load and a test.
inline void maskBlit(std::uint32_t* dst, const std::uint8_t* cov, int n, std::uint32_t rgb,
                     std::uint32_t alpha) noexcept
{
    const __m128i zero = _mm_setzero_si128();
    const __m128i s16 = _mm_unpacklo_epi8(_mm_set1_epi32(static_cast<int>(rgb)), zero);
    const __m128i kAlpha = _mm_set1_epi16(static_cast<short>(alpha)), k127 = _mm_set1_epi16(127),
                  k1 = _mm_set1_epi16(1), k256 = _mm_set1_epi16(256);
    const __m128i rgbMask = _mm_set1_epi32(0x00FFFFFF);
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        std::uint32_t c4 = 0;
        std::memcpy(&c4, cov + i, 4);
        if (c4 == 0)
            continue;
        const __m128i c8 = _mm_cvtsi32_si128(static_cast<int>(c4));
        __m128i t = _mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(c8, zero), kAlpha), k127); // cov·alpha + 127
        t = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(t, k1), _mm_srli_epi16(t, 8)), 8);       // exact / 255
        const __m128i a = _mm_add_epi16(t, _mm_srli_epi16(t, 7));                               // 255 → 256
        const __m128i inv = _mm_sub_epi16(k256, a);
        const __m128i a2 = _mm_unpacklo_epi16(a, a), i2 = _mm_unpacklo_epi16(inv, inv); // a0 a0 a1 a1 a2 a2 a3 a3
        const __m128i aLo = _mm_unpacklo_epi32(a2, a2), aHi = _mm_unpackhi_epi32(a2, a2); // a0 ×4 a1 ×4 | a2, a3
        const __m128i iLo = _mm_unpacklo_epi32(i2, i2), iHi = _mm_unpackhi_epi32(i2, i2);
        const __m128i old = _mm_loadu_si128(reinterpret_cast<const __m128i*>(dst + i));
        const __m128i lo = _mm_srli_epi16(
            _mm_add_epi16(_mm_mullo_epi16(s16, aLo), _mm_mullo_epi16(_mm_unpacklo_epi8(old, zero), iLo)), 8);
        const __m128i hi = _mm_srli_epi16(
            _mm_add_epi16(_mm_mullo_epi16(s16, aHi), _mm_mullo_epi16(_mm_unpackhi_epi8(old, zero), iHi)), 8);
        const __m128i blended = _mm_and_si128(_mm_packus_epi16(lo, hi), rgbMask);
        const __m128i z8 = _mm_cmpeq_epi8(c8, zero);                                    // 0xFF where cov == 0
        const __m128i keep = _mm_unpacklo_epi16(_mm_unpacklo_epi8(z8, z8), _mm_unpacklo_epi8(z8, z8)); // per pixel
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i),
                         _mm_or_si128(_mm_and_si128(keep, old), _mm_andnot_si128(keep, blended)));
    }
    maskBlitScalar(dst + i, cov + i, n - i, rgb, alpha);
}
#else
inline void blendSpan(std::uint32_t* dst, int n, std::uint32_t rgb, std::uint32_t a256) noexcept
{
    blendSpanScalar(dst, n, rgb, a256);
}
inline void maskBlit(std::uint32_t* dst, const std::uint8_t* cov, int n, std::uint32_t rgb,
                     std::uint32_t alpha) noexcept
{
    maskBlitScalar(dst, cov, n, rgb, alpha);
}
#endif
} // namespace base::simd
