// The 0–127 index gain law of faders, sends, returns, master and headphones (ported from v1 core/util/GainLaw.h; the
// mixer goldens carry its table and check it bit for bit):
//   0        silence
//   1–9      linear in dB from −54 dB (1) to −41 dB (9)   (freesp16's interpolation of the coarse ladder)
//   10–100   (i/100)^2                                    (100 = 0 dB, the default)
//   101–127  2^(ln(i/100) / ln 1.27)                      (127 = ×2, +6.02 dB)
// Sends and headphones use the same table × 0.5 (their 127 = unity).
#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace dsp
{
class GainLaw
{
public:
    static constexpr int kMaxIndex = 127;

    static int clampIndex(int index) noexcept
    {
        return index < 0 ? 0 : (index > kMaxIndex ? kMaxIndex : index);
    }

    template <std::floating_point F>
    static int clampIndex(F index) noexcept
    {
        if (! std::isfinite(index) || index <= static_cast<F>(0))
            return 0;
        if (index >= static_cast<F>(kMaxIndex))
            return kMaxIndex;
        return static_cast<int>(index);
    }

    static double gainExact(int index) noexcept
    {
        if (index <= 0)
            return 0.0;
        if (index > kMaxIndex)
            index = kMaxIndex;
        if (index < 10)
        {
            const double db = -54.0 + (index - 1) * (13.0 / 8.0);
            return std::pow(10.0, db / 20.0);
        }
        const double x = index / 100.0;
        if (index <= 100)
            return x * x;
        return std::exp2(std::log(x) / std::log(1.27));
    }

    template <std::floating_point F>
    static double gainExact(F index) noexcept
    {
        return gainExact(clampIndex(index));
    }

    // Precomputed IEEE-754 bit patterns for GainLaw::gain(0..127), matching static_cast<float>(gainExact(i))
    // bit-for-bit in .rodata with zero runtime initialization guards.
    inline static constexpr std::array<std::uint32_t, kMaxIndex + 1> kGainBits {{
        0x00000000u, 0x3b02c2f2u, 0x3b1da9beu, 0x3b3e195bu, 0x3b653545u, 0x3b8a2e77u, 0x3ba69c0du, 0x3bc8e2d9u,
        0x3bf236e2u, 0x3c1205c6u, 0x3c23d70au, 0x3c463f14u, 0x3c6bedfau, 0x3c8a71deu, 0x3ca0902eu, 0x3cb851ecu,
        0x3cd1b717u, 0x3cecbfb1u, 0x3d04b5ddu, 0x3d13dd98u, 0x3d23d70au, 0x3d34a234u, 0x3d463f14u, 0x3d58adacu,
        0x3d6bedfau, 0x3d800000u, 0x3d8a71deu, 0x3d954c98u, 0x3da0902eu, 0x3dac3c9fu, 0x3db851ecu, 0x3dc4d014u,
        0x3dd1b717u, 0x3ddf06f7u, 0x3decbfb1u, 0x3dfae148u, 0x3e04b5ddu, 0x3e0c2f83u, 0x3e13dd98u, 0x3e1bc01au,
        0x3e23d70au, 0x3e2c2268u, 0x3e34a234u, 0x3e3d566du, 0x3e463f14u, 0x3e4f5c29u, 0x3e58adacu, 0x3e62339cu,
        0x3e6bedfau, 0x3e75dcc6u, 0x3e800000u, 0x3e852bd4u, 0x3e8a71deu, 0x3e8fd220u, 0x3e954c98u, 0x3e9ae148u,
        0x3ea0902eu, 0x3ea6594bu, 0x3eac3c9fu, 0x3eb23a2au, 0x3eb851ecu, 0x3ebe83e4u, 0x3ec4d014u, 0x3ecb367au,
        0x3ed1b717u, 0x3ed851ecu, 0x3edf06f7u, 0x3ee5d639u, 0x3eecbfb1u, 0x3ef3c361u, 0x3efae148u, 0x3f010cb3u,
        0x3f04b5ddu, 0x3f086c22u, 0x3f0c2f83u, 0x3f100000u, 0x3f13dd98u, 0x3f17c84bu, 0x3f1bc01au, 0x3f1fc505u,
        0x3f23d70au, 0x3f27f62bu, 0x3f2c2268u, 0x3f305bc0u, 0x3f34a234u, 0x3f38f5c3u, 0x3f3d566du, 0x3f41c433u,
        0x3f463f14u, 0x3f4ac711u, 0x3f4f5c29u, 0x3f53fe5du, 0x3f58adacu, 0x3f5d6a16u, 0x3f62339cu, 0x3f670a3du,
        0x3f6bedfau, 0x3f70ded3u, 0x3f75dcc6u, 0x3f7ae7d5u, 0x3f800000u, 0x3f83bf53u, 0x3f8790deu, 0x3f8b74c9u,
        0x3f8f6b40u, 0x3f93746bu, 0x3f979073u, 0x3f9bbf82u, 0x3fa001c2u, 0x3fa4575bu, 0x3fa8c077u, 0x3fad3d3fu,
        0x3fb1cddcu, 0x3fb67277u, 0x3fbb2b3bu, 0x3fbff84eu, 0x3fc4d9dcu, 0x3fc9d00cu, 0x3fcedb07u, 0x3fd3faf7u,
        0x3fd93005u, 0x3fde7a59u, 0x3fe3da1cu, 0x3fe94f77u, 0x3feeda92u, 0x3ff47b97u, 0x3ffa32aeu, 0x40000000u,
    }};
    static_assert(kGainBits.size() == static_cast<std::size_t>(kMaxIndex + 1));
    static_assert(kGainBits[0] == 0x00000000u);
    static_assert(kGainBits[50] == 0x3e800000u);
    static_assert(kGainBits[100] == 0x3f800000u);
    static_assert(kGainBits[127] == 0x40000000u);

    // Table lookup in .rodata, safe on the audio thread (zero runtime initialization guards).
    static float gain(int index) noexcept
    {
        return std::bit_cast<float>(kGainBits[static_cast<std::size_t>(clampIndex(index))]);
    }

    template <std::floating_point F>
    static float gain(F index) noexcept
    {
        return gain(clampIndex(index));
    }

    static double decibels(int index) noexcept
    {
        const double g = gainExact(index);
        return g > 0.0 ? 20.0 * std::log10(g) : -std::numeric_limits<double>::infinity();
    }

    template <std::floating_point F>
    static double decibels(F index) noexcept
    {
        return decibels(clampIndex(index));
    }

    // Semantic gain helpers (SSOT): keep master / headphone / send curves from drifting. masterGain is the
    // plain fader law; headphoneGain and sendGain apply the shared × 0.5 (their 127 = unity).
    static float masterGain(int index) noexcept { return gain(index); }
    template <std::floating_point F>
    static float masterGain(F index) noexcept { return gain(clampIndex(index)); }

    static float headphoneGain(int index) noexcept { return gain(index) * 0.5f; }
    template <std::floating_point F>
    static float headphoneGain(F index) noexcept { return gain(clampIndex(index)) * 0.5f; }

    static float sendGain(int index) noexcept { return gain(index) * 0.5f; }
    template <std::floating_point F>
    static float sendGain(F index) noexcept { return gain(clampIndex(index)) * 0.5f; }
};
} // namespace dsp
