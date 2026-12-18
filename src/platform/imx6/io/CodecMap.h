// The unit's codec group as data and pure conversions (plan §13.1 "CodecGroup"): how the logical channels of the
// internal audio device map onto the three PCMs of the board (boards/Sp16Board.h). Host-testable; the ALSA side is
// platform/imx6/audio/CodecGroup.
//
// The internal device's logical channels, in the order the app maps them (hal OutputPort pairs):
//   outputs  0/1 MAIN, 2/3 OUT 3-4, 4/5 OUT 5-6, 6/7 OUT 7-8, 8/9 PHONES, 10/11 FILTER SEND (with the loop)
//   inputs   0/1 LINE IN, 2/3 FILTER RETURN (with the loop)
#pragma once

#include "platform/imx6/boards/Sp16Board.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace platform::imx6::io
{
constexpr int kTdmPairs = 4;              // MAIN, OUT 3-4, OUT 5-6, OUT 7-8 on the TDM PCM
constexpr int kLogicalPairsMain = kTdmPairs;
constexpr int kPhonesFirst = 2 * kTdmPairs; // logical output channel of PHONES L
constexpr int kSendFirst = kPhonesFirst + 2;

// "main:12/14,out34:8/10,…" over `map` (ports main, out34, out56, out78). False (map unchanged) on bad syntax, an
// unknown port or a channel outside 0…15.
bool parseTdmMap(std::string_view text, boards::TdmMap& map) noexcept;

// Deterministic triangular-PDF (TPDF) dither state for 16-bit TDM quantization (zero rand(), zero heap alloc).
struct TpdfDitherState
{
    std::uint32_t state = 0x6D2B79F5u;

    constexpr std::uint32_t nextU32() noexcept
    {
        std::uint32_t x = state;
        if (x == 0u)
            x = 0x6D2B79F5u;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        state = x;
        return x;
    }

    // Triangular PDF noise sample in [-1.0f, +1.0f] LSB.
    inline float nextTpdf() noexcept
    {
        const std::uint32_t r = nextU32();
        const float u1 = static_cast<float>(r & 0xFFFFu) * (1.0f / 65536.0f);
        const float u2 = static_cast<float>(r >> 16) * (1.0f / 65536.0f);
        return u1 - u2;
    }
};

// RT-safe C1-transparent DAC soft clipper (the Mixer stays 100% linear when MasterLimiter is off; CodecGroup
// applies mainGain = −0.5f (−6.02 dB), so the AK4458 hard-clips only past |sample × gain| > 1.0f, i.e. a float
// master above 2.0f): identity — bit-exact, zero rounding — up to the 0.95f knee (−0.45 dBFS DAC = 1.90f float
// master); above it 0.95f + 0.049f·tanh((|v| − 0.95f)·(1.0f/0.049f)) — C1-continuous, slope 1 at the knee,
// asymptote 0.999f (−0.01 dBFS DAC), so quantization never sees a raw clamp edge. NaN/±Inf → 0. Static,
// stateless, allocation-free; the in-knee branch (the 99.9% case) skips the tanh entirely.
inline float softClipDacUnit(float v) noexcept
{
    if (! std::isfinite(v))
        return 0.0f;
    const float a = std::fabs(v);
    if (a <= 0.95f) [[likely]]
        return v; // bit-exact linear up to −0.45 dBFS DAC (1.90f float master)
    constexpr float kKnee = 0.95f;
    constexpr float kHead = 0.049f; // asymptote 0.999f (−0.01 dBFS DAC), C1 slope = 1 at 0.95f
    return std::copysign(kKnee + kHead * std::tanh((a - kKnee) * (1.0f / kHead)), v);
}

// The logical pairs → the 16-channel interleaved S16 TDM frame (unused slots 0), × gain. Each logical channel is
// quantized to one 32-bit signed word (0x1p31f scale, round-half-away, clamped to ±0x7fffffff, NaN → 0: the AK4458
// TDM256 slots are 32 bits on the wire, SSOT-10) and stored in two consecutive 16-bit frame slots: the high half in
// out[slot], the low half in out[slot + 1] whenever slot is even and no explicit mapping occupies slot + 1; an
// odd-slot mapping keeps a single 16-bit slot (its word's high half). `logical` holds kTdmPairs·2 channel pointers
// (null = silent). When `dither` is non-null, applies TPDF dither to non-zero samples at the word's LSB.
// `softClip` (CodecGroup's MAIN path): apply softClipDacUnit to the DAC-domain sample × gain before quantization;
// false (default) = the exact raw-clamp behavior, bit for bit.
void packTdm(std::span<const float* const> logical, int frames, const boards::TdmMap& map, float gain,
             std::int16_t* interleaved, TpdfDitherState* dither = nullptr, bool softClip = false) noexcept;
// A stereo pair → interleaved S24_LE (low-aligned in 32 bits) × gain; null = silence.
void packS24(const float* left, const float* right, int frames, float gain, std::int32_t* interleaved) noexcept;
// Interleaved stereo S24_LE → a planar pair × gain.
void unpackS24(const std::int32_t* interleaved, int frames, float* left, float* right, float gain = 1.0f) noexcept;
inline void unpackS24(const std::int32_t* interleaved, int frames, float gain, float* left, float* right) noexcept
{
    unpackS24(interleaved, frames, left, right, gain);
}

// The PHONES pair's packing stage (SSOT-10): a fixed 64-frame stereo S24 delay + quantization, so PHONES lags MAIN
// by exactly one period the way the stock phones path does. pack() emits history[i − 64] while it stores the
// quantized input, so the delayed stream is continuous across calls (mmap chunks and RW periods alike).
// Scales by 0x1p23f (8388608.0f), clamps to [−8388608, +8388607], NaN → 0; the NEON and scalar paths are
// bit-exact. Audio thread: a fixed 2·64-int32 ring, zero heap, zero locks.
class PhonesOutput
{
public:
    static constexpr int kDelayFrames = 64; // one period behind MAIN (stock phones latency parity)
    void reset() noexcept;                 // stream start / recover / sleep wake: zero history
    // left/right may be null (that channel packs as silence); out receives 2·frames interleaved S24_LE words.
    // `softClip` (CodecGroup's PHONES path): apply softClipDacUnit to the DAC-domain sample × gain before
    // quantization; false (default) = the exact raw-clamp behavior, bit for bit.
    void pack(const float* left, const float* right, int frames, float gain, std::int32_t* out,
              bool softClip = false) noexcept;

private:
    std::array<std::int32_t, 2 * kDelayFrames> history_ {};
    unsigned cursor_ = 0;
};

// The HP CUTOFF control voltage: the 12-bit DAC code (DAC7811 on /dev/dac_spi4.0) of afs.hpCutoff 0…1023, kept in
// the board's calibrated span 4…3276: 4 + 3272·(i/1023)³ (v1 AnalogBoard, an exponential-looking sweep in Hz).
constexpr int kDacMin = 4, kDacMax = 3276;
unsigned hpCutoffDacCode(int value1023) noexcept;

namespace detail
{
constexpr double constexprLn(double x) noexcept
{
    int k = 0;
    while (x > 1.0)
    {
        x *= 0.5;
        ++k;
    }
    while (x < 0.5)
    {
        x *= 2.0;
        --k;
    }
    const double y = (x - 1.0) / (x + 1.0);
    const double y2 = y * y;
    double term = y;
    double sum = y;
    for (int n = 1; n <= 20; ++n)
    {
        term *= y2;
        sum += term / static_cast<double>(2 * n + 1);
    }
    constexpr double kLn2 = 0.693147180559945309417232121458176568;
    return 2.0 * sum + static_cast<double>(k) * kLn2;
}

constexpr double constexprExp(double x) noexcept
{
    constexpr double kLn2 = 0.693147180559945309417232121458176568;
    constexpr double kInvLn2 = 1.442695040888963407359924681001892137;
    const int k = static_cast<int>(x * kInvLn2 + (x >= 0.0 ? 0.5 : -0.5));
    const double r = x - static_cast<double>(k) * kLn2;
    double term = 1.0;
    double sum = 1.0;
    for (int n = 1; n <= 24; ++n)
    {
        term *= r / static_cast<double>(n);
        sum += term;
    }
    double scale = 1.0;
    if (k >= 0)
    {
        for (int i = 0; i < k; ++i)
            scale *= 2.0;
    }
    else
    {
        for (int i = 0; i < -k; ++i)
            scale *= 0.5;
    }
    return sum * scale;
}

consteval std::array<std::int16_t, 1024> makeStockDac7811Lut() noexcept
{
    std::array<std::int16_t, 1024> lut {};
    constexpr int kFlatEnd = 56;
    constexpr int kMaxPot = 1023;
    const double logRatio = constexprLn(static_cast<double>(kDacMax) / static_cast<double>(kDacMin));
    for (int i = 0; i <= kMaxPot; ++i)
    {
        if (i <= kFlatEnd)
        {
            lut[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(kDacMin);
            continue;
        }
        const double t = static_cast<double>(i - kFlatEnd) / static_cast<double>(kMaxPot - kFlatEnd);
        const double raw = static_cast<double>(kDacMin) * constexprExp(t * logRatio);
        const int rounded = static_cast<int>(raw + 0.5);
        const int clamped = rounded < kDacMin ? kDacMin : (rounded > kDacMax ? kDacMax : rounded);
        lut[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(clamped);
    }
    return lut;
}
} // namespace detail

// Stock LUT 0x0085d450: flat 4 for i <= 56, exponential 4 * (3276/4)^((i-56)/(1023-56)) above, clamped [4..3276].
inline constexpr std::array<std::int16_t, 1024> kStockDac7811Lut = detail::makeStockDac7811Lut();

constexpr const std::array<std::int16_t, 1024>& stockDac7811Lut() noexcept { return kStockDac7811Lut; }

constexpr unsigned stockDac7811Code(int pot0to1023) noexcept
{
    const int idx = pot0to1023 < 0 ? 0 : (pot0to1023 > 1023 ? 1023 : pot0to1023);
    return static_cast<unsigned>(kStockDac7811Lut[static_cast<std::size_t>(idx)]);
}
// ERR-11 (QRT1001 DWX3865 RY5400/RY6200; EP085_Main_R 0x0037db48 / 0x005361a4): GPIO5_IO05 (pin 133, SEL_xDSF/THRU)
// = 0 keeps AK4458 DRY -> MAIN OUT and AK4452 Send -> Prophet-6 -> AK5386 Return active for normal send/return
// operation; 1 is Factory Audio Test Mode hard-wiring AK4458 MAIN directly through the analog filter.
constexpr unsigned char filterSelectLevel(bool = false) noexcept { return 0; }
// The vendor DAC driver's synchronous write returns 0 on success, a generic one 2: both are a sent word.
constexpr bool dacWriteOk(long result) noexcept { return result == 0 || result == 2; }

struct UnitLatencyProfile
{
    const char* name;
    int periodFrames;
    int periods;
    float roundTripMs;
};

constexpr float audioLatencyMs(int periodFrames, int periods, int sampleRate = 44100) noexcept
{
    if (periodFrames <= 0 || periods <= 0 || sampleRate <= 0)
        return 0.0f;
    return static_cast<float>(periodFrames * periods) * 1000.0f / static_cast<float>(sampleRate);
}

inline constexpr std::array<UnitLatencyProfile, 4> kUnitLatencyProfiles {{
    {"64x3", 64, 3, audioLatencyMs(64, 3)},
    {"128x3", 128, 3, audioLatencyMs(128, 3)},
    {"256x3", 256, 3, audioLatencyMs(256, 3)},
    {"512x3", 512, 3, audioLatencyMs(512, 3)},
}};

constexpr const UnitLatencyProfile* findLatencyProfile(std::string_view name) noexcept
{
    if (name == "64x3" || name == "ultra-low")
        return &kUnitLatencyProfiles[0];
    if (name == "128x3" || name == "low")
        return &kUnitLatencyProfiles[1];
    if (name == "256x3" || name == "balanced")
        return &kUnitLatencyProfiles[2];
    if (name == "512x3" || name == "safe")
        return &kUnitLatencyProfiles[3];
    return nullptr;
}
} // namespace platform::imx6::io
