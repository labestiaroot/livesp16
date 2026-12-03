// Clean-room synthetic RFC-9639 FLAC stream builder for unit and fuzz tests (tests/unit/services only).
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace flactest
{
enum class SubframeMode
{
    Verbatim,
    Fixed1,
    Fixed2,
    Fixed3,
    Fixed4,
    Lpc2,
    Constant
};

struct FlacSpec
{
    int sampleRate = 44100;
    int channels = 1;
    int bitsPerSample = 16;
    int blockSize = 256;
    bool midSide = false;
    bool zeroTotalSamples = false;
    SubframeMode mode = SubframeMode::Fixed2;
};

namespace detail
{
inline std::uint8_t crc8(const std::uint8_t* data, std::size_t n) noexcept
{
    std::uint8_t c = 0;
    for (std::size_t i = 0; i < n; ++i)
    {
        c ^= data[i];
        for (int b = 0; b < 8; ++b)
            c = (c & 0x80u) != 0 ? static_cast<std::uint8_t>((c << 1) ^ 0x07u) : static_cast<std::uint8_t>(c << 1);
    }
    return c;
}

inline std::uint16_t crc16(const std::uint8_t* data, std::size_t n) noexcept
{
    std::uint16_t c = 0;
    for (std::size_t i = 0; i < n; ++i)
    {
        c ^= static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[i]) << 8);
        for (int b = 0; b < 8; ++b)
            c = (c & 0x8000u) != 0 ? static_cast<std::uint16_t>((c << 1) ^ 0x8005u) : static_cast<std::uint16_t>(c << 1);
    }
    return c;
}

class BitWriter
{
public:
    std::vector<std::uint8_t> bytes;

    void writeByte(std::uint8_t b)
    {
        alignZero();
        bytes.push_back(b);
    }

    void writeBits(int n, std::uint32_t v)
    {
        for (int i = n - 1; i >= 0; --i)
        {
            cur_ = static_cast<std::uint8_t>((cur_ << 1) | ((v >> i) & 1u));
            if (++bitPos_ == 8)
            {
                bytes.push_back(cur_);
                cur_ = 0;
                bitPos_ = 0;
            }
        }
    }

    void writeSignedBits(int n, std::int32_t v)
    {
        const std::uint32_t mask = n >= 32 ? 0xFFFFFFFFu : ((1u << n) - 1u);
        writeBits(n, static_cast<std::uint32_t>(v) & mask);
    }

    void writeUnary(std::uint32_t zeros)
    {
        for (std::uint32_t i = 0; i < zeros; ++i)
            writeBits(1, 0u);
        writeBits(1, 1u);
    }

    void alignZero()
    {
        if (bitPos_ > 0)
        {
            cur_ <<= (8 - bitPos_);
            bytes.push_back(cur_);
            cur_ = 0;
            bitPos_ = 0;
        }
    }

private:
    std::uint8_t cur_ = 0;
    int bitPos_ = 0;
};

inline void appendUtf8Number(std::vector<std::uint8_t>& out, std::uint32_t v)
{
    if (v <= 0x7Fu)
    {
        out.push_back(static_cast<std::uint8_t>(v));
    }
    else if (v <= 0x7FFu)
    {
        out.push_back(static_cast<std::uint8_t>(0xC0u | (v >> 6)));
        out.push_back(static_cast<std::uint8_t>(0x80u | (v & 0x3Fu)));
    }
    else if (v <= 0xFFFFu)
    {
        out.push_back(static_cast<std::uint8_t>(0xE0u | (v >> 12)));
        out.push_back(static_cast<std::uint8_t>(0x80u | ((v >> 6) & 0x3Fu)));
        out.push_back(static_cast<std::uint8_t>(0x80u | (v & 0x3Fu)));
    }
    else
    {
        out.push_back(static_cast<std::uint8_t>(0xF0u | (v >> 18)));
        out.push_back(static_cast<std::uint8_t>(0x80u | ((v >> 12) & 0x3Fu)));
        out.push_back(static_cast<std::uint8_t>(0x80u | ((v >> 6) & 0x3Fu)));
        out.push_back(static_cast<std::uint8_t>(0x80u | (v & 0x3Fu)));
    }
}

inline void writeResidual(BitWriter& bw, const std::int32_t* res, int count)
{
    // codingMethod = 0 (4-bit Rice param), partOrder = 0 (single partition)
    bw.writeBits(2, 0u);
    bw.writeBits(4, 0u);

    std::uint32_t maxU = 0;
    std::uint32_t maxAbs = 0;
    for (int i = 0; i < count; ++i)
    {
        const std::int32_t r = res[i];
        const std::uint32_t u = r >= 0 ? static_cast<std::uint32_t>(r) * 2u : static_cast<std::uint32_t>(-r) * 2u - 1u;
        maxU = std::max(maxU, u);
        maxAbs = std::max(maxAbs, r >= 0 ? static_cast<std::uint32_t>(r) : static_cast<std::uint32_t>(-static_cast<std::int64_t>(r)));
    }

    int riceParam = 0;
    while (riceParam < 14 && (maxU >> riceParam) > 16u)
        ++riceParam;

    if ((maxU >> riceParam) <= 64u)
    {
        bw.writeBits(4, static_cast<std::uint32_t>(riceParam));
        for (int i = 0; i < count; ++i)
        {
            const std::int32_t r = res[i];
            const std::uint32_t u =
                r >= 0 ? static_cast<std::uint32_t>(r) * 2u : static_cast<std::uint32_t>(-r) * 2u - 1u;
            const std::uint32_t q = u >> riceParam;
            const std::uint32_t rem = riceParam > 0 ? (u & ((1u << riceParam) - 1u)) : 0u;
            bw.writeUnary(q);
            if (riceParam > 0)
                bw.writeBits(riceParam, rem);
        }
    }
    else
    {
        bw.writeBits(4, 15u); // escape
        const int rawBits = std::clamp(static_cast<int>(std::bit_width(maxAbs)) + 1, 1, 31);
        bw.writeBits(5, static_cast<std::uint32_t>(rawBits));
        for (int i = 0; i < count; ++i)
            bw.writeSignedBits(rawBits, res[i]);
    }
}

inline void writeSubframe(BitWriter& bw, const std::int32_t* samples, int blockSize, int bps, SubframeMode mode)
{
    if (mode == SubframeMode::Constant)
    {
        bw.writeBits(8, 0x00u);
        bw.writeSignedBits(bps, samples[0]);
        return;
    }
    if (mode == SubframeMode::Verbatim || blockSize < 8)
    {
        bw.writeBits(8, 1u << 1);
        for (int i = 0; i < blockSize; ++i)
            bw.writeSignedBits(bps, samples[i]);
        return;
    }
    if (mode >= SubframeMode::Fixed1 && mode <= SubframeMode::Fixed4)
    {
        const int order = static_cast<int>(mode) - static_cast<int>(SubframeMode::Fixed1) + 1;
        bw.writeBits(8, static_cast<std::uint32_t>((8 + order) << 1));
        for (int i = 0; i < order; ++i)
            bw.writeSignedBits(bps, samples[i]);
        std::vector<std::int32_t> res(static_cast<std::size_t>(blockSize - order));
        for (int i = order; i < blockSize; ++i)
        {
            std::int64_t pred = 0;
            if (order == 1)
                pred = samples[i - 1];
            else if (order == 2)
                pred = 2LL * samples[i - 1] - samples[i - 2];
            else if (order == 3)
                pred = 3LL * (static_cast<std::int64_t>(samples[i - 1]) - samples[i - 2]) + samples[i - 3];
            else if (order == 4)
                pred = 4LL * samples[i - 1] - 6LL * samples[i - 2] + 4LL * samples[i - 3] - samples[i - 4];
            res[static_cast<std::size_t>(i - order)] = static_cast<std::int32_t>(samples[i] - pred);
        }
        writeResidual(bw, res.data(), blockSize - order);
        return;
    }

    // LPC order 2: coeffs = {256, -128}, shift = 8 (pred = (256*x[-1] - 128*x[-2]) >> 8), 12-bit signed coeffs.
    constexpr int kOrder = 2;
    constexpr int kPrec = 12;
    constexpr int kShift = 8;
    constexpr std::array<std::int32_t, kOrder> kCoeffs {256, -128};
    bw.writeBits(8, static_cast<std::uint32_t>((32 + kOrder - 1) << 1));
    for (int i = 0; i < kOrder; ++i)
        bw.writeSignedBits(bps, samples[i]);
    bw.writeBits(4, static_cast<std::uint32_t>(kPrec - 1));
    bw.writeSignedBits(5, kShift);
    for (int j = 0; j < kOrder; ++j)
        bw.writeSignedBits(kPrec, kCoeffs[static_cast<std::size_t>(j)]);
    std::vector<std::int32_t> res(static_cast<std::size_t>(blockSize - kOrder));
    for (int i = kOrder; i < blockSize; ++i)
    {
        const std::int64_t sum =
            static_cast<std::int64_t>(kCoeffs[0]) * samples[i - 1] + static_cast<std::int64_t>(kCoeffs[1]) * samples[i - 2];
        const std::int64_t pred = sum >> kShift;
        res[static_cast<std::size_t>(i - kOrder)] = static_cast<std::int32_t>(samples[i] - pred);
    }
    writeResidual(bw, res.data(), blockSize - kOrder);
}
} // namespace detail

// Encodes planar signed integer samples (one vector per channel, each same length, values within bps signed range)
// into a valid RFC-9639 FLAC byte stream.
inline std::vector<unsigned char> encodeFlac(const FlacSpec& spec, const std::vector<std::vector<std::int32_t>>& planar)
{
    const std::int64_t totalFrames = planar.empty() ? 0 : static_cast<std::int64_t>(planar[0].size());
    const int minBs = std::clamp(spec.blockSize, 16, 65535);
    const int maxBs = std::max(minBs, 256);

    std::vector<unsigned char> out;
    out.insert(out.end(), {'f', 'L', 'a', 'C'});
    // Metadata block 0: last=1, type=0 (STREAMINFO), length=34
    out.push_back(0x80u);
    out.push_back(0x00u);
    out.push_back(0x00u);
    out.push_back(34u);

    auto pushBe16 = [&](std::uint16_t v) {
        out.push_back(static_cast<unsigned char>((v >> 8) & 0xFFu));
        out.push_back(static_cast<unsigned char>(v & 0xFFu));
    };
    pushBe16(static_cast<std::uint16_t>(minBs));
    pushBe16(static_cast<std::uint16_t>(maxBs));
    out.insert(out.end(), 6, 0x00u); // min/max frame size unknown

    const std::uint64_t storedSamples = spec.zeroTotalSamples ? 0ULL : static_cast<std::uint64_t>(totalFrames);
    const std::uint64_t packed =
        (static_cast<std::uint64_t>(spec.sampleRate & 0xFFFFF) << 44) |
        (static_cast<std::uint64_t>((spec.channels - 1) & 0x7) << 41) |
        (static_cast<std::uint64_t>((spec.bitsPerSample - 1) & 0x1F) << 36) |
        (storedSamples & 0xFFFFFFFFFULL);
    for (int i = 7; i >= 0; --i)
        out.push_back(static_cast<unsigned char>((packed >> (8 * i)) & 0xFFu));
    out.insert(out.end(), 16, 0x00u); // MD5

    const int srCode = spec.sampleRate == 44100 ? 9 : (spec.sampleRate == 48000 ? 10 : 13);
    const int ssCode = spec.bitsPerSample == 8 ? 1 : (spec.bitsPerSample == 16 ? 4 : (spec.bitsPerSample == 24 ? 6 : 0));
    const int chAssign = (spec.midSide && spec.channels == 2) ? 10 : (spec.channels - 1);

    std::uint32_t frameIdx = 0;
    for (std::int64_t at = 0; at < totalFrames; ++frameIdx)
    {
        const int bs = static_cast<int>(std::min<std::int64_t>(minBs, totalFrames - at));
        detail::BitWriter frame;
        frame.writeByte(0xFFu);
        frame.writeByte(0xF8u); // fixed block size strategy
        frame.writeByte(static_cast<std::uint8_t>((7 << 4) | srCode)); // bsCode=7 (16-bit blocksize)
        frame.writeByte(static_cast<std::uint8_t>((chAssign << 4) | (ssCode << 1)));
        detail::appendUtf8Number(frame.bytes, frameIdx);
        frame.writeByte(static_cast<std::uint8_t>(((bs - 1) >> 8) & 0xFFu));
        frame.writeByte(static_cast<std::uint8_t>((bs - 1) & 0xFFu));
        if (srCode == 13)
        {
            frame.writeByte(static_cast<std::uint8_t>((spec.sampleRate >> 8) & 0xFFu));
            frame.writeByte(static_cast<std::uint8_t>(spec.sampleRate & 0xFFu));
        }
        frame.writeByte(detail::crc8(frame.bytes.data(), frame.bytes.size()));

        std::vector<std::vector<std::int32_t>> chSamples(static_cast<std::size_t>(spec.channels),
                                                         std::vector<std::int32_t>(static_cast<std::size_t>(bs)));
        if (chAssign == 10)
        {
            for (int i = 0; i < bs; ++i)
            {
                const std::int64_t l = planar[0][static_cast<std::size_t>(at + i)];
                const std::int64_t r = planar[1][static_cast<std::size_t>(at + i)];
                const std::int64_t side = l - r;
                const std::int64_t mid = ((l + r) - (side & 1LL)) / 2LL;
                chSamples[0][static_cast<std::size_t>(i)] = static_cast<std::int32_t>(mid);
                chSamples[1][static_cast<std::size_t>(i)] = static_cast<std::int32_t>(side);
            }
        }
        else
        {
            for (int c = 0; c < spec.channels; ++c)
                for (int i = 0; i < bs; ++i)
                    chSamples[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] =
                        planar[static_cast<std::size_t>(c)][static_cast<std::size_t>(at + i)];
        }

        for (int c = 0; c < spec.channels; ++c)
        {
            const int subBps = spec.bitsPerSample + (chAssign == 10 && c == 1 ? 1 : 0);
            detail::writeSubframe(frame, chSamples[static_cast<std::size_t>(c)].data(), bs, subBps, spec.mode);
        }
        frame.alignZero();
        const std::uint16_t fCrc = detail::crc16(frame.bytes.data(), frame.bytes.size());
        frame.writeByte(static_cast<std::uint8_t>((fCrc >> 8) & 0xFFu));
        frame.writeByte(static_cast<std::uint8_t>(fCrc & 0xFFu));

        out.insert(out.end(), frame.bytes.begin(), frame.bytes.end());
        at += bs;
    }
    return out;
}
} // namespace flactest
