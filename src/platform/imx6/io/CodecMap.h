// The unit's codec group as data and pure conversions (plan §13.1 "CodecGroup"): how the logical channels of the
// internal audio device map onto the three PCMs of the board (boards/Sp16Board.h). Host-testable; the ALSA side is
// platform/imx6/audio/CodecGroup.
//
// The internal device's logical channels, in the order the app maps them (hal OutputPort pairs):
//   outputs  0/1 MAIN, 2/3 OUT 3-4, 4/5 OUT 5-6, 6/7 OUT 7-8, 8/9 PHONES, 10/11 FILTER SEND (with the loop)
//   inputs   0/1 LINE IN, 2/3 FILTER RETURN (with the loop)
#pragma once

#include "platform/imx6/boards/Sp16Board.h"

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

// The logical pairs → the 16-channel interleaved S16 TDM frame (unused channels 0), × gain. `logical` holds
// kTdmPairs·2 channel pointers (null = silent). When `dither` is non-null, applies TPDF dither to non-zero samples.
void packTdm(std::span<const float* const> logical, int frames, const boards::TdmMap& map, float gain,
             std::int16_t* interleaved, TpdfDitherState* dither = nullptr) noexcept;
// A stereo pair → interleaved S24_LE (low-aligned in 32 bits) × gain; null = silence.
void packS24(const float* left, const float* right, int frames, float gain, std::int32_t* interleaved) noexcept;
// Interleaved stereo S24_LE → a planar pair × gain.
void unpackS24(const std::int32_t* interleaved, int frames, float* left, float* right, float gain = 1.0f) noexcept;
inline void unpackS24(const std::int32_t* interleaved, int frames, float gain, float* left, float* right) noexcept
{
    unpackS24(interleaved, frames, left, right, gain);
}

// The HP CUTOFF control voltage: the 12-bit DAC code (DAC7811 on /dev/dac_spi4.0) of afs.hpCutoff 0…1023, kept in
// the board's calibrated span 4…3276: 4 + 3272·(i/1023)³ (v1 AnalogBoard, an exponential-looking sweep in Hz).
constexpr int kDacMin = 4, kDacMax = 3276;
unsigned hpCutoffDacCode(int value1023) noexcept;
// ERR-11 (QRT1001 DWX3865 RY5400/RY6200; EP085_Main_R 0x0037db48 / 0x005361a4): GPIO5_IO05 (pin 133, SEL_xDSF/THRU)
// = 0 keeps AK4458 DRY -> MAIN OUT and AK4452 Send -> Prophet-6 -> AK5386 Return active for normal send/return
// operation; 1 is Factory Audio Test Mode hard-wiring AK4458 MAIN directly through the analog filter.
constexpr unsigned char filterSelectLevel(bool /*filterIn*/) noexcept { return 0; }
// The vendor DAC driver's synchronous write returns 0 on success, a generic one 2: both are a sent word.
constexpr bool dacWriteOk(long result) noexcept { return result == 0 || result == 2; }
} // namespace platform::imx6::io
