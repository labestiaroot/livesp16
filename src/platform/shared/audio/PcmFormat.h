// The interleaved integer sample formats the ALSA devices run in, and their float conversions (shared by the codec
// and a USB interface; host-testable, no ALSA here).
//
//   S16_LE  16-bit, full scale ±2^15                              (the codec's main PCM)
//   S24_LE  24-bit in the LOW three bytes of a 32-bit word,       (the AK4452 PHONES, the filter loop, the unit's
//           full scale ±2^23; the top byte is padding: sign-      LINE IN capture on the i.MX6 SSI)
//           extended from bit 23 on read, never trusted
//   S32_LE  the full 32-bit word, MSB-aligned, full scale ±2^31   (USB class-compliant interfaces: a 24-bit converter
//                                                                  fills the top three bytes)
//
// S24_LE and S32_LE both take 4 bytes per sample but differ by 8 bits of alignment: reading one as the other is
// −48 dB (S24 as S32) or garbage (S32 as S24). Each PCM keeps the format it was opened with (technical review §1).
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

namespace platform::shared
{
enum class PcmFormat : std::uint8_t { S16, S24, S32 };

constexpr std::size_t pcmBytes(PcmFormat f) noexcept { return f == PcmFormat::S16 ? 2 : 4; }
constexpr const char* pcmName(PcmFormat f) noexcept
{
    return f == PcmFormat::S16 ? "S16_LE" : (f == PcmFormat::S24 ? "S24_LE" : "S32_LE");
}

// Round to nearest with saturation, no libm call per sample (the A9 has no single-instruction lrintf in softfp builds).
inline std::int16_t toS16(float x) noexcept
{
    if (! std::isfinite(x))
        return std::isnan(x) ? static_cast<std::int16_t>(0)
                             : (x > 0.0f ? static_cast<std::int16_t>(32767) : static_cast<std::int16_t>(-32767));
    x = x > 1.0f ? 1.0f : (x < -1.0f ? -1.0f : x);
    const float s = x * 32767.0f;
    return static_cast<std::int16_t>(static_cast<int>(s + (s >= 0.0f ? 0.5f : -0.5f)));
}

// S24_LE: a sign-extended 24-bit sample in the low three bytes of a 32-bit word (ALSA's S24_LE container).
inline std::int32_t toS24(float x) noexcept
{
    if (! std::isfinite(x))
        return std::isnan(x) ? 0 : (x > 0.0f ? 8388607 : -8388607);
    x = x > 1.0f ? 1.0f : (x < -1.0f ? -1.0f : x);
    const float s = x * 8388607.0f;
    return static_cast<std::int32_t>(s + (s >= 0.0f ? 0.5f : -0.5f));
}

// S32_LE: the full 32-bit word. 2147483520 is the largest float below 2^31, so a full-scale sample cannot overflow.
inline std::int32_t toS32(float x) noexcept
{
    if (! std::isfinite(x))
        return std::isnan(x) ? 0 : (x > 0.0f ? 2147483520 : -2147483520);
    x = x > 1.0f ? 1.0f : (x < -1.0f ? -1.0f : x);
    return static_cast<std::int32_t>(x * 2147483520.0f);
}

inline float fromS16(std::int16_t v) noexcept { return static_cast<float>(v) * (1.0f / 32768.0f); }
// The padding byte is ignored: bit 23 is the sign whatever the SSI/SDMA put above it.
inline float fromS24(std::int32_t v) noexcept
{
    return static_cast<float>(static_cast<std::int32_t>(static_cast<std::uint32_t>(v) << 8) >> 8) * (1.0f / 8388608.0f);
}
inline float fromS32(std::int32_t v) noexcept { return static_cast<float>(v) * (1.0f / 2147483648.0f); }

// Channels [first, first + count) of `frames` interleaved frames of `channels` channels in `format` → planar float
// dst[0 … count) (each `frames` long). Audio thread: no allocation.
inline void deinterleave(const void* src, PcmFormat format, unsigned channels, unsigned first, unsigned count,
                         float* const* dst, unsigned frames) noexcept
{
    if (frames == 0 || count == 0 || src == nullptr || dst == nullptr)
        return;
    for (unsigned c = 0; c < count; ++c)
    {
        float* out = dst[c];
        const unsigned at = first + c;
        if (format == PcmFormat::S16)
        {
            const auto* in = static_cast<const std::int16_t*>(src) + at;
            for (unsigned i = 0; i < frames; ++i, in += channels)
                out[i] = fromS16(*in);
        }
        else
        {
            const auto* in = static_cast<const std::int32_t*>(src) + at;
            if (format == PcmFormat::S24)
                for (unsigned i = 0; i < frames; ++i, in += channels)
                    out[i] = fromS24(*in);
            else
                for (unsigned i = 0; i < frames; ++i, in += channels)
                    out[i] = fromS32(*in);
        }
    }
}

// Planar float src[0 … count) → channels [first, first + count) of `frames` interleaved frames of `channels` channels
// in `format` (the other channels untouched). Audio thread: no allocation.
inline void interleave(const float* const* src, unsigned count, void* dst, PcmFormat format, unsigned channels,
                       unsigned first, unsigned frames) noexcept
{
    if (frames == 0 || count == 0 || src == nullptr || dst == nullptr)
        return;
    for (unsigned c = 0; c < count; ++c)
    {
        const float* in = src[c];
        const unsigned at = first + c;
        if (format == PcmFormat::S16)
        {
            auto* out = static_cast<std::int16_t*>(dst) + at;
            for (unsigned i = 0; i < frames; ++i, out += channels)
                *out = toS16(in[i]);
        }
        else
        {
            auto* out = static_cast<std::int32_t*>(dst) + at;
            if (format == PcmFormat::S24)
                for (unsigned i = 0; i < frames; ++i, out += channels)
                    *out = toS24(in[i]);
            else
                for (unsigned i = 0; i < frames; ++i, out += channels)
                    *out = toS32(in[i]);
        }
    }
}
} // namespace platform::shared
