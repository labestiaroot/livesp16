// PR-COV-1 Pass 2 QA — Partition 1: Services Codecs
// Targeted regressions, error paths, and branch coverage for:
//   - services::library::FlacDecoder (P0-01 mono->stereo, >2ch Int16 mixdown, maxFrames < 0, probe/header/subframe)
//   - services::interop::sp16::ValueTreeCodec (INT64_MIN, trailing zlib garbage, deflate errors, Reader bounds/types)
//   - services::store::ModelCodec (sanitizeProject locks/clamps/enums, decodeStruct/decodeValue error branches, limits)
#include "FlacTestEncoder.h"

#include "services/interop/sp16/ValueTreeCodec.h"
#include "services/library/FlacDecoder.h"
#include "services/store/ModelCodec.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
using services::library::decodeFlac;
using services::library::decodeFlacDynamic;
using services::library::MemorySource;
using services::library::probeFlac;
using services::library::probeFlacMeta;

namespace vt = services::interop::sp16;
namespace store = services::store;
namespace cbor = services::store::cbor;

// -----------------------------------------------------------------------------
// Local RFC-9639 FLAC synthetic builders (extends FlacTestEncoder.h coverage)
// -----------------------------------------------------------------------------

void pushBe16(std::vector<unsigned char>& out, std::uint16_t v)
{
    out.push_back(static_cast<unsigned char>((v >> 8) & 0xFFu));
    out.push_back(static_cast<unsigned char>(v & 0xFFu));
}

void pushBe24(std::vector<unsigned char>& out, std::uint32_t v)
{
    out.push_back(static_cast<unsigned char>((v >> 16) & 0xFFu));
    out.push_back(static_cast<unsigned char>((v >> 8) & 0xFFu));
    out.push_back(static_cast<unsigned char>(v & 0xFFu));
}

void appendMetaHeader(std::vector<unsigned char>& out, bool isLast, int blockType, std::uint32_t blockLen)
{
    out.push_back(
        static_cast<unsigned char>((isLast ? 0x80u : 0x00u) | (static_cast<unsigned int>(blockType) & 0x7Fu)));
    pushBe24(out, blockLen);
}

std::vector<unsigned char> makeFlacHeader(int sampleRate, int channels, int bps, int minBs, int maxBs,
                                          std::uint64_t totalSamples, bool isLast = true)
{
    std::vector<unsigned char> out;
    out.insert(out.end(), {'f', 'L', 'a', 'C'});
    appendMetaHeader(out, isLast, 0, 34u);
    pushBe16(out, static_cast<std::uint16_t>(minBs));
    pushBe16(out, static_cast<std::uint16_t>(maxBs));
    out.insert(out.end(), 6, 0x00u);

    const std::uint64_t packed = (static_cast<std::uint64_t>(sampleRate & 0xFFFFF) << 44) |
                                 (static_cast<std::uint64_t>((channels - 1) & 0x7) << 41) |
                                 (static_cast<std::uint64_t>((bps - 1) & 0x1F) << 36) | (totalSamples & 0xFFFFFFFFFULL);
    for (int i = 7; i >= 0; --i)
        out.push_back(static_cast<unsigned char>((packed >> (8 * i)) & 0xFFu));
    out.insert(out.end(), 16, 0x00u);
    return out;
}

struct CustomFrameHeader
{
    bool variableBlock = false;
    int bsCode = 7;
    int srCode = 9;
    int chAssign = 0;
    int ssCode = 4;
    int reservedBit = 0;
    int blockSize = 16;
    int sampleRate = 44100;
    std::vector<unsigned char> utf8Number{0x00u};
};

flactest::detail::BitWriter beginCustomFrame(const CustomFrameHeader& h)
{
    flactest::detail::BitWriter bw;
    bw.writeByte(0xFFu);
    bw.writeByte(h.variableBlock ? 0xF9u : 0xF8u);
    bw.writeByte(static_cast<std::uint8_t>(((h.bsCode & 0x0F) << 4) | (h.srCode & 0x0F)));
    bw.writeByte(
        static_cast<std::uint8_t>(((h.chAssign & 0x0F) << 4) | ((h.ssCode & 0x07) << 1) | (h.reservedBit & 1)));
    for (const unsigned char u : h.utf8Number)
        bw.writeByte(u);
    if (h.bsCode == 6)
        bw.writeByte(static_cast<std::uint8_t>((h.blockSize - 1) & 0xFF));
    else if (h.bsCode == 7)
    {
        bw.writeByte(static_cast<std::uint8_t>(((h.blockSize - 1) >> 8) & 0xFF));
        bw.writeByte(static_cast<std::uint8_t>((h.blockSize - 1) & 0xFF));
    }
    if (h.srCode == 12)
        bw.writeByte(static_cast<std::uint8_t>((h.sampleRate / 1000) & 0xFF));
    else if (h.srCode == 13)
    {
        bw.writeByte(static_cast<std::uint8_t>((h.sampleRate >> 8) & 0xFF));
        bw.writeByte(static_cast<std::uint8_t>(h.sampleRate & 0xFF));
    }
    else if (h.srCode == 14)
    {
        const int tens = h.sampleRate / 10;
        bw.writeByte(static_cast<std::uint8_t>((tens >> 8) & 0xFF));
        bw.writeByte(static_cast<std::uint8_t>(tens & 0xFF));
    }
    bw.writeByte(flactest::detail::crc8(bw.bytes.data(), bw.bytes.size()));
    return bw;
}

void finishCustomFrame(std::vector<unsigned char>& out, flactest::detail::BitWriter& bw, bool corruptCrc16 = false)
{
    bw.alignZero();
    std::uint16_t fCrc = flactest::detail::crc16(bw.bytes.data(), bw.bytes.size());
    if (corruptCrc16)
        fCrc = static_cast<std::uint16_t>(fCrc ^ 0x0001u);
    bw.writeByte(static_cast<std::uint8_t>((fCrc >> 8) & 0xFFu));
    bw.writeByte(static_cast<std::uint8_t>(fCrc & 0xFFu));
    out.insert(out.end(), bw.bytes.begin(), bw.bytes.end());
}

void writeCustomResidual(flactest::detail::BitWriter& bw, const std::int32_t* res, int blockSize, int predictorOrder,
                         std::uint32_t codingMethod, std::uint32_t partOrder, bool useEscape, int escapeRawBits = -1)
{
    bw.writeBits(2, codingMethod);
    bw.writeBits(4, partOrder);

    const int paramBits = codingMethod == 0u ? 4 : 5;
    const std::uint32_t escapeParam = codingMethod == 0u ? 15u : 31u;
    const int numPartitions = 1 << static_cast<int>(partOrder);
    const int partSamples = blockSize / numPartitions;

    int idx = 0;
    for (int p = 0; p < numPartitions; ++p)
    {
        const int count = (p == 0) ? (partSamples - predictorOrder) : partSamples;
        if (useEscape)
        {
            bw.writeBits(paramBits, escapeParam);
            if (escapeRawBits == 0)
            {
                bw.writeBits(5, 0u);
                idx += count;
                continue;
            }
            int rawBits = escapeRawBits;
            if (rawBits < 0)
            {
                std::uint32_t maxMag = 0;
                for (int i = 0; i < count; ++i)
                {
                    const std::int64_t r = res[idx + i];
                    const std::uint32_t mag = static_cast<std::uint32_t>(r < 0 ? -r : r);
                    maxMag = std::max(maxMag, mag);
                }
                rawBits = std::clamp(static_cast<int>(std::bit_width(maxMag)) + 1, 1, 31);
            }
            bw.writeBits(5, static_cast<std::uint32_t>(rawBits));
            for (int i = 0; i < count; ++i)
                bw.writeSignedBits(rawBits, res[idx + i]);
            idx += count;
            continue;
        }

        std::uint32_t maxU = 0;
        for (int i = 0; i < count; ++i)
        {
            const std::int64_t r = res[idx + i];
            const std::uint32_t u =
                r >= 0 ? static_cast<std::uint32_t>(r) * 2u : static_cast<std::uint32_t>(-r) * 2u - 1u;
            maxU = std::max(maxU, u);
        }
        int riceParam = 0;
        const int maxRice = codingMethod == 0u ? 14 : 30;
        while (riceParam < maxRice && (maxU >> riceParam) > 16u)
            ++riceParam;
        bw.writeBits(paramBits, static_cast<std::uint32_t>(riceParam));
        for (int i = 0; i < count; ++i)
        {
            const std::int64_t r = res[idx + i];
            const std::uint32_t u =
                r >= 0 ? static_cast<std::uint32_t>(r) * 2u : static_cast<std::uint32_t>(-r) * 2u - 1u;
            bw.writeUnary(u >> riceParam);
            if (riceParam > 0)
                bw.writeBits(riceParam, u & ((1u << riceParam) - 1u));
        }
        idx += count;
    }
}

void writeConstantSubframe(flactest::detail::BitWriter& bw, int subframeBps, std::int32_t value, int wastedBits = 0)
{
    bw.writeBits(8, wastedBits > 0 ? 0x01u : 0x00u);
    if (wastedBits > 0)
        bw.writeUnary(static_cast<std::uint32_t>(wastedBits - 1));
    bw.writeSignedBits(subframeBps - wastedBits, value);
}

void writeFixedSubframe(flactest::detail::BitWriter& bw, const std::int32_t* samples, int blockSize, int subframeBps,
                        int order, std::uint32_t codingMethod = 0u, std::uint32_t partOrder = 0u,
                        bool useEscape = false, int escapeRawBits = -1, int wastedBits = 0)
{
    bw.writeBits(8, static_cast<std::uint32_t>(((8 + order) << 1) | (wastedBits > 0 ? 1 : 0)));
    if (wastedBits > 0)
        bw.writeUnary(static_cast<std::uint32_t>(wastedBits - 1));
    const int bps = subframeBps - wastedBits;
    for (int i = 0; i < order; ++i)
        bw.writeSignedBits(bps, samples[i]);

    std::vector<std::int32_t> res(static_cast<std::size_t>(blockSize - order));
    for (int i = order; i < blockSize; ++i)
    {
        std::int64_t pred = 0;
        switch (order)
        {
        case 0:
            pred = 0;
            break;
        case 1:
            pred = samples[i - 1];
            break;
        case 2:
            pred = 2LL * samples[i - 1] - samples[i - 2];
            break;
        case 3:
            pred = 3LL * (static_cast<std::int64_t>(samples[i - 1]) - samples[i - 2]) + samples[i - 3];
            break;
        case 4:
            pred = 4LL * samples[i - 1] - 6LL * samples[i - 2] + 4LL * samples[i - 3] - samples[i - 4];
            break;
        default:
            break;
        }
        res[static_cast<std::size_t>(i - order)] =
            static_cast<std::int32_t>(static_cast<std::int64_t>(samples[i]) - pred);
    }
    writeCustomResidual(bw, res.data(), blockSize, order, codingMethod, partOrder, useEscape, escapeRawBits);
}

void writeFixed1FromResiduals(flactest::detail::BitWriter& bw, int subframeBps, std::int32_t warmup,
                              const std::vector<std::int32_t>& res, int wastedBits = 0)
{
    bw.writeBits(8, static_cast<std::uint32_t>((9 << 1) | (wastedBits > 0 ? 1 : 0)));
    if (wastedBits > 0)
        bw.writeUnary(static_cast<std::uint32_t>(wastedBits - 1));
    bw.writeSignedBits(subframeBps - wastedBits, warmup);
    const int blockSize = static_cast<int>(res.size()) + 1;
    writeCustomResidual(bw, res.data(), blockSize, 1, 0u, 0u, true, 31);
}

void writeLpcSubframe(flactest::detail::BitWriter& bw, const std::int32_t* samples, int blockSize, int subframeBps,
                      int prec, int shift, const std::vector<std::int32_t>& coeffs)
{
    const int order = static_cast<int>(coeffs.size());
    bw.writeBits(8, static_cast<std::uint32_t>((32 + order - 1) << 1));
    for (int i = 0; i < order; ++i)
        bw.writeSignedBits(subframeBps, samples[i]);
    bw.writeBits(4, static_cast<std::uint32_t>(prec - 1));
    bw.writeSignedBits(5, shift);
    for (int j = 0; j < order; ++j)
        bw.writeSignedBits(prec, coeffs[static_cast<std::size_t>(j)]);

    std::vector<std::int32_t> res(static_cast<std::size_t>(blockSize - order));
    for (int i = order; i < blockSize; ++i)
    {
        std::int64_t sum = 0;
        for (int j = 0; j < order; ++j)
            sum += static_cast<std::int64_t>(coeffs[static_cast<std::size_t>(j)]) *
                   static_cast<std::int64_t>(samples[i - 1 - j]);
        res[static_cast<std::size_t>(i - order)] =
            static_cast<std::int32_t>(static_cast<std::int64_t>(samples[i]) - (sum >> shift));
    }
    writeCustomResidual(bw, res.data(), blockSize, order, 0u, 0u, false);
}

std::int16_t expectedInt16(std::int32_t v, int bps) noexcept
{
    if (bps == 8)
        return static_cast<std::int16_t>(std::clamp<std::int32_t>(v, -128, 127) * 256);
    return static_cast<std::int16_t>(std::clamp<std::int32_t>(v, -32768, 32767));
}

float expectedFloat(std::int32_t v, int bps) noexcept
{
    if (bps == 8)
        return static_cast<float>(std::clamp<std::int32_t>(v, -128, 127)) * (1.0f / 128.0f);
    if (bps == 16)
        return static_cast<float>(std::clamp<std::int32_t>(v, -32768, 32767)) * (1.0f / 32768.0f);
    constexpr std::int32_t kMin24 = -(1 << 23);
    constexpr std::int32_t kMax24 = (1 << 23) - 1;
    return static_cast<float>(std::clamp<std::int32_t>(v, kMin24, kMax24)) * (1.0f / 8388608.0f);
}

// -----------------------------------------------------------------------------
// Local ValueTreeCodec and ModelCodec helpers
// -----------------------------------------------------------------------------

std::vector<std::byte> bytesOf(std::initializer_list<int> vals)
{
    std::vector<std::byte> out;
    out.reserve(vals.size());
    for (const int x : vals)
        out.push_back(static_cast<std::byte>(x));
    return out;
}

bool hasWarning(const store::DecodeReport& report, std::string_view needle)
{
    return std::any_of(report.warnings.begin(), report.warnings.end(),
                       [&](const std::string& w) { return w.find(needle) != std::string::npos; });
}

void corruptEffectSlot(model::EffectSlot& slot)
{
    slot.type = static_cast<model::EffectType>(99);
    slot.preset.origin = static_cast<model::PresetOrigin>(99);
    slot.plugin.mark.origin = static_cast<model::PresetOrigin>(99);
    slot.memory.resize(1);
    slot.memory[0].type = static_cast<model::EffectType>(99);
    slot.memory[0].preset.origin = static_cast<model::PresetOrigin>(99);
    slot.sidechain.kind = model::BusKind::Track;
    slot.sidechain.index = static_cast<std::uint8_t>(base::kTracks + 5);
    slot.sidechain.rack = base::kRacks + 5;
    slot.sidechain.tap = static_cast<model::SidechainTap>(99);
}

} // namespace

// =============================================================================
// 1. FlacDecoder
// =============================================================================

TEST_CASE("cov1.flac: P0-01 mono 8/16/24-bit decodes cleanly into stereo with L == R", "[cov1][services][flac]")
{
    constexpr int kFrames = 64;
    for (const int bps : {8, 16, 24})
    {
        INFO("bps=" << bps);
        std::vector<std::int32_t> mono(kFrames);
        for (int i = 0; i < kFrames; ++i)
        {
            if (bps == 8)
                mono[static_cast<std::size_t>(i)] = (i * 5) % 240 - 120;
            else if (bps == 16)
                mono[static_cast<std::size_t>(i)] = (i * 977) % 60000 - 30000;
            else
                mono[static_cast<std::size_t>(i)] = (i * 199999) % 12000000 - 6000000;
        }

        flactest::FlacSpec spec;
        spec.sampleRate = 44100;
        spec.channels = 1;
        spec.bitsPerSample = bps;
        spec.blockSize = 32;
        spec.mode = flactest::SubframeMode::Verbatim;
        const auto bytes = flactest::encodeFlac(spec, {mono});

        MemorySource probeSrc(bytes.data(), bytes.size());
        auto metaRes = probeFlacMeta(probeSrc);
        REQUIRE(metaRes.ok());
        const auto& meta = metaRes.value();
        REQUIRE(meta.info.channels == 1);
        REQUIRE(meta.info.bitsPerSample == bps);

        // decodeFlac -> Int16 stereo
        {
            MemorySource src(bytes.data(), bytes.size());
            std::vector<std::int16_t> l(kFrames, 0), r(kFrames, 0);
            std::int16_t* dst[2]{l.data(), r.data()};
            auto res = decodeFlac(src, meta, kFrames, dst, nullptr, 2, 11u);
            REQUIRE(res.ok());
            CHECK(res.value().decodedFrames == kFrames);
            CHECK_FALSE(res.value().truncated);
            CHECK(res.value().clipped == (bps == 24));
            for (std::size_t i = 0; i < static_cast<std::size_t>(kFrames); ++i)
            {
                const std::int16_t want = expectedInt16(mono[i], bps);
                CHECK(l[i] == want);
                CHECK(r[i] == want);
            }
        }

        // decodeFlac -> Float32 stereo
        {
            MemorySource src(bytes.data(), bytes.size());
            std::vector<float> l(kFrames, 0.0f), r(kFrames, 0.0f);
            float* dst[2]{l.data(), r.data()};
            auto res = decodeFlac(src, meta, kFrames, nullptr, dst, 2, 11u);
            REQUIRE(res.ok());
            CHECK(res.value().decodedFrames == kFrames);
            CHECK_FALSE(res.value().clipped);
            for (std::size_t i = 0; i < static_cast<std::size_t>(kFrames); ++i)
            {
                const double want = static_cast<double>(expectedFloat(mono[i], bps));
                CHECK(static_cast<double>(l[i]) == Catch::Approx(want).margin(1e-7));
                CHECK(static_cast<double>(r[i]) == Catch::Approx(want).margin(1e-7));
            }
        }

        // decodeFlacDynamic -> Int16 stereo
        {
            MemorySource src(bytes.data(), bytes.size());
            std::vector<std::int16_t> out16[2];
            std::vector<float> outF[2];
            auto res = decodeFlacDynamic(src, meta, 0, 0, 2, true, out16, outF, 11u);
            REQUIRE(res.ok());
            REQUIRE(out16[0].size() == static_cast<std::size_t>(kFrames));
            REQUIRE(out16[1].size() == static_cast<std::size_t>(kFrames));
            CHECK(outF[0].empty());
            CHECK(outF[1].empty());
            for (std::size_t i = 0; i < static_cast<std::size_t>(kFrames); ++i)
            {
                const std::int16_t want = expectedInt16(mono[i], bps);
                CHECK(out16[0][i] == want);
                CHECK(out16[1][i] == want);
            }
        }

        // decodeFlacDynamic -> Float32 stereo
        {
            MemorySource src(bytes.data(), bytes.size());
            std::vector<std::int16_t> out16[2];
            std::vector<float> outF[2];
            auto res = decodeFlacDynamic(src, meta, 0, 0, 2, false, out16, outF, 11u);
            REQUIRE(res.ok());
            REQUIRE(outF[0].size() == static_cast<std::size_t>(kFrames));
            REQUIRE(outF[1].size() == static_cast<std::size_t>(kFrames));
            CHECK(out16[0].empty());
            CHECK(out16[1].empty());
            for (std::size_t i = 0; i < static_cast<std::size_t>(kFrames); ++i)
            {
                const double want = static_cast<double>(expectedFloat(mono[i], bps));
                CHECK(static_cast<double>(outF[0][i]) == Catch::Approx(want).margin(1e-7));
                CHECK(static_cast<double>(outF[1][i]) == Catch::Approx(want).margin(1e-7));
            }
        }
    }
}

TEST_CASE("cov1.flac: >2ch Int16 and Float mixdown plus invalid target rejection", "[cov1][services][flac]")
{
    constexpr int kFrames = 32;
    const std::array<std::int32_t, 5> vals{1000, 2000, 3000, 4000, 5000};
    std::vector<std::vector<std::int32_t>> planar;
    for (const std::int32_t v : vals)
        planar.emplace_back(kFrames, v);

    flactest::FlacSpec spec;
    spec.sampleRate = 44100;
    spec.channels = 5;
    spec.bitsPerSample = 16;
    spec.blockSize = 32;
    spec.mode = flactest::SubframeMode::Constant;
    const auto bytes = flactest::encodeFlac(spec, planar);

    MemorySource probeSrc(bytes.data(), bytes.size());
    auto metaRes = probeFlacMeta(probeSrc);
    REQUIRE(metaRes.ok());
    const auto& meta = metaRes.value();
    REQUIRE(meta.info.channels == 5);

    {
        MemorySource src(bytes.data(), bytes.size());
        std::vector<std::int16_t> l(kFrames, 0), r(kFrames, 0);
        std::int16_t* dst[2]{l.data(), r.data()};
        auto res = decodeFlac(src, meta, kFrames, dst, nullptr, 2, 0u);
        REQUIRE(res.ok());
        CHECK(res.value().decodedFrames == kFrames);
        for (std::size_t i = 0; i < static_cast<std::size_t>(kFrames); ++i)
        {
            CHECK(l[i] == 3000);
            CHECK(r[i] == 3000);
        }
    }

    // Asymmetric 3ch: evens = {1000, 5000} -> 3000, odds = {8000} -> 8000.
    {
        const std::vector<std::vector<std::int32_t>> ch3{
            std::vector<std::int32_t>(kFrames, 1000),
            std::vector<std::int32_t>(kFrames, 8000),
            std::vector<std::int32_t>(kFrames, 5000),
        };
        flactest::FlacSpec s3 = spec;
        s3.channels = 3;
        const auto b3 = flactest::encodeFlac(s3, ch3);
        MemorySource p3(b3.data(), b3.size());
        auto m3 = probeFlacMeta(p3);
        REQUIRE(m3.ok());

        {
            MemorySource src(b3.data(), b3.size());
            std::vector<std::int16_t> l(kFrames, 0), r(kFrames, 0);
            std::int16_t* dst[2]{l.data(), r.data()};
            REQUIRE(decodeFlac(src, m3.value(), kFrames, dst, nullptr, 2, 0u).ok());
            CHECK(l[0] == 3000);
            CHECK(r[0] == 8000);
        }
        {
            MemorySource src(b3.data(), b3.size());
            std::vector<std::int16_t> l(kFrames, 0);
            std::int16_t* dst[1]{l.data()};
            REQUIRE(decodeFlac(src, m3.value(), kFrames, dst, nullptr, 1, 0u).ok());
            CHECK(l[0] == 3000);
        }
        {
            MemorySource src(b3.data(), b3.size());
            std::vector<float> l(kFrames, 0.0f), r(kFrames, 0.0f);
            float* dst[2]{l.data(), r.data()};
            REQUIRE(decodeFlac(src, m3.value(), kFrames, nullptr, dst, 2, 0u).ok());
            CHECK(static_cast<double>(l[0]) == Catch::Approx(3000.0 / 32768.0).margin(1e-6));
            CHECK(static_cast<double>(r[0]) == Catch::Approx(8000.0 / 32768.0).margin(1e-6));
        }
        {
            MemorySource src(b3.data(), b3.size());
            std::vector<float> l(kFrames, 0.0f);
            float* dst[1]{l.data()};
            REQUIRE(decodeFlac(src, m3.value(), kFrames, nullptr, dst, 1, 0u).ok());
            CHECK(static_cast<double>(l[0]) == Catch::Approx(3000.0 / 32768.0).margin(1e-6));
        }
        {
            MemorySource src(b3.data(), b3.size());
            std::vector<std::int16_t> out16[2];
            std::vector<float> outF[2];
            REQUIRE(decodeFlacDynamic(src, m3.value(), 0, 0, 2, true, out16, outF, 0u).ok());
            REQUIRE(out16[0].size() == static_cast<std::size_t>(kFrames));
            CHECK(out16[0][0] == 3000);
            CHECK(out16[1][0] == 8000);
        }
        {
            MemorySource src(b3.data(), b3.size());
            std::vector<std::int16_t> out16[2];
            std::vector<float> outF[2];
            REQUIRE(decodeFlacDynamic(src, m3.value(), 0, 0, 2, false, out16, outF, 0u).ok());
            REQUIRE(outF[0].size() == static_cast<std::size_t>(kFrames));
            CHECK(static_cast<double>(outF[0][0]) == Catch::Approx(3000.0 / 32768.0).margin(1e-6));
            CHECK(static_cast<double>(outF[1][0]) == Catch::Approx(8000.0 / 32768.0).margin(1e-6));
        }
    }

    std::vector<std::int16_t> l(kFrames, 0), r(kFrames, 0);
    std::int16_t* dst[2]{l.data(), r.data()};
    std::vector<std::int16_t> dyn16[2];
    std::vector<float> dynF[2];
    MemorySource sErr(bytes.data(), bytes.size());
    CHECK_FALSE(decodeFlac(sErr, meta, -1, dst, nullptr, 2, 0u).ok());
    CHECK_FALSE(decodeFlac(sErr, meta, kFrames, dst, nullptr, 0, 0u).ok());
    CHECK_FALSE(decodeFlac(sErr, meta, kFrames, dst, nullptr, 3, 0u).ok());
    CHECK_FALSE(decodeFlac(sErr, meta, kFrames, nullptr, nullptr, 2, 0u).ok());
    CHECK_FALSE(decodeFlacDynamic(sErr, meta, 0, 0, 0, true, dyn16, dynF, 0u).ok());
    CHECK_FALSE(decodeFlacDynamic(sErr, meta, 0, 0, 3, true, dyn16, dynF, 0u).ok());
}

TEST_CASE("cov1.flac: probeFlacMeta error paths, metadata limits, and frame clamping", "[cov1][services][flac]")
{
    auto probe = [](const std::vector<unsigned char>& bytes)
    {
        MemorySource src(bytes.data(), bytes.size());
        return probeFlacMeta(src);
    };

    CHECK_FALSE(probe({}).ok());
    {
        std::vector<unsigned char> shortFile(41, 0x00u);
        shortFile[0] = 'f';
        shortFile[1] = 'L';
        shortFile[2] = 'a';
        shortFile[3] = 'C';
        CHECK_FALSE(probe(shortFile).ok());
        MemorySource shortSrc(shortFile.data(), shortFile.size());
        CHECK_FALSE(probeFlac(shortSrc).ok());
    }
    {
        auto badMagic = makeFlacHeader(44100, 1, 16, 16, 256, 0);
        badMagic[3] = 'X';
        CHECK_FALSE(probe(badMagic).ok());
    }
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 256, 0);
        b[4] = static_cast<unsigned char>(0x80u | 127u);
        CHECK_FALSE(probe(b).ok());
    }
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 256, 0);
        b[4] = static_cast<unsigned char>(0x80u | 4u);
        CHECK_FALSE(probe(b).ok());
    }
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 256, 0);
        b[7] = 33u;
        CHECK_FALSE(probe(b).ok());
        b[7] = 35u;
        b.push_back(0u);
        CHECK_FALSE(probe(b).ok());
    }
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 256, 0, false);
        appendMetaHeader(b, true, 0, 34u);
        b.insert(b.end(), 34, 0u);
        CHECK_FALSE(probe(b).ok());
    }
    CHECK_FALSE(probe(makeFlacHeader(44100, 1, 16, 15, 256, 0)).ok());
    CHECK_FALSE(probe(makeFlacHeader(44100, 1, 16, 64, 32, 0)).ok());
    CHECK_FALSE(probe(makeFlacHeader(0, 1, 16, 16, 256, 0)).ok());
    CHECK_FALSE(probe(makeFlacHeader(384001, 1, 16, 16, 256, 0)).ok());
    for (const int badBps : {12, 20, 32})
    {
        auto r = probe(makeFlacHeader(44100, 1, badBps, 16, 256, 0));
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().message.find("Unsupported") != std::string::npos);
    }
    {
        auto r = probe(makeFlacHeader(44100, 8, 16, 16, 256, 0));
        REQUIRE(r.ok());
        CHECK(r.value().info.channels == 8);
    }
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 256, 0, false);
        for (int i = 0; i < 256; ++i)
            appendMetaHeader(b, i == 255, 1, 0u);
        auto r = probe(b);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().detail.find("unterminated") != std::string::npos);
    }
    CHECK_FALSE(probe(makeFlacHeader(44100, 1, 16, 16, 256, 0, false)).ok());
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 256, 0, false);
        appendMetaHeader(b, true, 1, 100u);
        b.insert(b.end(), 10, 0u);
        CHECK_FALSE(probe(b).ok());
    }
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 256, 1000);
        auto r = probe(b);
        REQUIRE(r.ok());
        CHECK(r.value().info.frames == 0);
        CHECK(r.value().info.truncated);
        std::vector<std::int16_t> l(16, 0);
        std::int16_t* dst[1]{l.data()};
        MemorySource src(b.data(), b.size());
        auto dec = decodeFlac(src, r.value(), 16, dst, nullptr, 1, 0u);
        REQUIRE(dec.ok());
        CHECK(dec.value().decodedFrames == 0);
        CHECK(dec.value().truncated);
    }
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 256, 1000000);
        b.insert(b.end(), 16, 0u);
        auto r = probe(b);
        REQUIRE(r.ok());
        CHECK(r.value().info.frames == 768);
        CHECK(r.value().info.truncated);
        MemorySource src(b.data(), b.size());
        auto info = probeFlac(src);
        REQUIRE(info.ok());
        CHECK(info.value().frames == 768);
    }
}

TEST_CASE("cov1.flac: frame header codes (UTF-8 1..7B, blockSize 1..15, sampleRate 0..14) and errors",
          "[cov1][services][flac]")
{
    auto decodeOne = [](const std::vector<unsigned char>& bytes, int maxFrames = -1)
    {
        MemorySource probeSrc(bytes.data(), bytes.size());
        auto meta = probeFlacMeta(probeSrc);
        REQUIRE(meta.ok());
        const int want = maxFrames >= 0 ? maxFrames : static_cast<int>(meta.value().info.frames);
        std::vector<std::int16_t> l(static_cast<std::size_t>(std::max(want, 1)), 0);
        std::int16_t* dst[1]{l.data()};
        MemorySource src(bytes.data(), bytes.size());
        return decodeFlac(src, meta.value(), want, dst, nullptr, 1, 0u);
    };

    const std::vector<std::vector<unsigned char>> validUtf8{
        {0x00u},
        {0xC2u, 0x80u},
        {0xE0u, 0x80u, 0x80u},
        {0xF0u, 0x80u, 0x80u, 0x80u},
        {0xF8u, 0x80u, 0x80u, 0x80u, 0x80u},
        {0xFCu, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u},
        {0xFEu, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u},
    };
    for (std::size_t i = 0; i < validUtf8.size(); ++i)
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 16, 16);
        CustomFrameHeader h;
        h.variableBlock = (i == 6);
        h.utf8Number = validUtf8[i];
        auto bw = beginCustomFrame(h);
        writeConstantSubframe(bw, 16, 123);
        finishCustomFrame(b, bw);
        auto r = decodeOne(b, 16);
        INFO("utf8 len=" << (i + 1));
        REQUIRE(r.ok());
        CHECK(r.value().decodedFrames == 16);
    }

    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 16, 16);
        CustomFrameHeader h;
        h.variableBlock = false;
        h.utf8Number = {0xFEu, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u, 0x80u};
        auto bw = beginCustomFrame(h);
        writeConstantSubframe(bw, 16, 1);
        finishCustomFrame(b, bw);
        CHECK_FALSE(decodeOne(b, 16).ok());
    }

    for (const auto& badUtf8 : std::vector<std::vector<unsigned char>>{{0xFFu}, {0x80u}, {0xC2u, 0x40u}})
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 16, 16);
        CustomFrameHeader h;
        h.utf8Number = badUtf8;
        auto bw = beginCustomFrame(h);
        writeConstantSubframe(bw, 16, 1);
        finishCustomFrame(b, bw);
        CHECK_FALSE(decodeOne(b, 16).ok());
    }

    const std::pair<int, int> bsCases[] = {
        {1, 192}, {2, 576},   {3, 1152},  {4, 2304},  {5, 4608},  {6, 16},     {7, 32},     {8, 256},
        {9, 512}, {10, 1024}, {11, 2048}, {12, 4096}, {13, 8192}, {14, 16384}, {15, 32768},
    };
    for (const auto& [code, bs] : bsCases)
    {
        INFO("bsCode=" << code << " bs=" << bs);
        auto b = makeFlacHeader(44100, 1, 16, 16, bs, static_cast<std::uint64_t>(bs));
        CustomFrameHeader h;
        h.bsCode = code;
        h.blockSize = bs;
        auto bw = beginCustomFrame(h);
        writeConstantSubframe(bw, 16, 77);
        finishCustomFrame(b, bw);
        MemorySource p(b.data(), b.size());
        auto meta = probeFlacMeta(p);
        REQUIRE(meta.ok());
        std::vector<std::int16_t> outL(static_cast<std::size_t>(bs), 0);
        std::int16_t* dst[1]{outL.data()};
        MemorySource src(b.data(), b.size());
        auto r = decodeFlac(src, meta.value(), bs, dst, nullptr, 1, 0u);
        REQUIRE(r.ok());
        CHECK(r.value().decodedFrames == bs);
        CHECK(outL[0] == 77);
        CHECK(outL[static_cast<std::size_t>(bs - 1)] == 77);
    }

    const std::pair<int, int> srCases[] = {
        {0, 44100}, {1, 88200}, {2, 176400}, {3, 192000}, {4, 8000},   {5, 16000},  {6, 22050},  {7, 24000},
        {8, 32000}, {9, 44100}, {10, 48000}, {11, 96000}, {12, 48000}, {13, 32000}, {14, 44100},
    };
    for (const auto& [code, sr] : srCases)
    {
        INFO("srCode=" << code << " sr=" << sr);
        auto b = makeFlacHeader(sr, 1, 16, 16, 16, 16);
        CustomFrameHeader h;
        h.srCode = code;
        h.sampleRate = sr;
        auto bw = beginCustomFrame(h);
        writeConstantSubframe(bw, 16, 55);
        finishCustomFrame(b, bw);
        auto r = decodeOne(b, 16);
        REQUIRE(r.ok());
        CHECK(r.value().decodedFrames == 16);
    }

    auto makeBase = []()
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 16, 16);
        CustomFrameHeader h;
        auto bw = beginCustomFrame(h);
        writeConstantSubframe(bw, 16, 9);
        finishCustomFrame(b, bw);
        return b;
    };

    {
        auto b = makeBase();
        b[42] = 0xFEu;
        CHECK_FALSE(decodeOne(b, 16).ok());
    }
    {
        auto b = makeBase();
        b[43] = 0xFAu;
        CHECK_FALSE(decodeOne(b, 16).ok());
    }
    {
        auto b = makeBase();
        b[49] ^= 0x55u;
        CHECK_FALSE(decodeOne(b, 16).ok());
    }
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 16, 16);
        CustomFrameHeader h;
        auto bw = beginCustomFrame(h);
        writeConstantSubframe(bw, 16, 9);
        finishCustomFrame(b, bw, true);
        auto r = decodeOne(b, 16);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().detail.find("CRC-16") != std::string::npos);
    }

    auto checkBadHeader = [&](const CustomFrameHeader& h)
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 16, 16);
        auto bw = beginCustomFrame(h);
        writeConstantSubframe(bw, 16, 9);
        finishCustomFrame(b, bw);
        CHECK_FALSE(decodeOne(b, 16).ok());
    };
    {
        CustomFrameHeader h;
        h.bsCode = 0;
        checkBadHeader(h);
    }
    {
        CustomFrameHeader h;
        h.srCode = 15;
        checkBadHeader(h);
    }
    {
        CustomFrameHeader h;
        h.reservedBit = 1;
        checkBadHeader(h);
    }
    {
        CustomFrameHeader h;
        h.chAssign = 11;
        checkBadHeader(h);
    }
    {
        CustomFrameHeader h;
        h.ssCode = 3;
        checkBadHeader(h);
    }
    {
        CustomFrameHeader h;
        h.ssCode = 2;
        checkBadHeader(h);
    }
    {
        CustomFrameHeader h;
        h.ssCode = 1;
        checkBadHeader(h);
    }
    {
        CustomFrameHeader h;
        h.chAssign = 1;
        checkBadHeader(h);
    }
    {
        CustomFrameHeader h;
        h.srCode = 10;
        checkBadHeader(h);
    }
    {
        CustomFrameHeader h;
        h.blockSize = 32;
        checkBadHeader(h);
    }
    {
        auto b = makeFlacHeader(44100, 1, 16, 16, 16, 16);
        CustomFrameHeader h;
        auto bw = beginCustomFrame(h);
        const std::array<std::int32_t, 16> zeros{};
        writeFixedSubframe(bw, zeros.data(), 16, 16, 0);
        bw.writeBits(1, 1u);
        finishCustomFrame(b, bw);
        auto r = decodeOne(b, 16);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().detail.find("padding") != std::string::npos);
    }
    {
        auto b = makeBase();
        b.pop_back();
        auto r = decodeOne(b, 16);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().detail.find("footer") != std::string::npos);
    }
}

TEST_CASE("cov1.flac: subframes (Fixed0..4, Constant, Verbatim, LPC, wastedBits, Rice 0/1, escape, L/S R/S M/S)",
          "[cov1][services][flac]")
{
    constexpr int kBs = 16;
    const std::array<std::int32_t, kBs> seq{0, 8, 24, 16, -8, -32, -16, 40, 80, 72, 48, 0, -24, -16, 16, 32};

    for (int order = 0; order <= 4; ++order)
    {
        for (const std::uint32_t method : {0u, 1u})
        {
            for (const bool useEscape : {false, true})
            {
                auto b = makeFlacHeader(44100, 1, 16, kBs, kBs, kBs);
                CustomFrameHeader h;
                h.blockSize = kBs;
                auto bw = beginCustomFrame(h);
                const std::uint32_t partOrder = ! useEscape ? 2u : 0u;
                writeFixedSubframe(bw, seq.data(), kBs, 16, order, method, partOrder, useEscape);
                finishCustomFrame(b, bw);

                MemorySource p(b.data(), b.size());
                auto meta = probeFlacMeta(p);
                REQUIRE(meta.ok());
                std::vector<std::int16_t> outL(kBs, 0);
                std::int16_t* dst[1]{outL.data()};
                MemorySource src(b.data(), b.size());
                auto res = decodeFlac(src, meta.value(), kBs, dst, nullptr, 1, 0u);
                INFO("order=" << order << " method=" << method << " esc=" << useEscape);
                REQUIRE(res.ok());
                for (std::size_t i = 0; i < static_cast<std::size_t>(kBs); ++i)
                    CHECK(outL[i] == static_cast<std::int16_t>(seq[i]));
            }
        }
    }

    {
        auto b = makeFlacHeader(44100, 1, 16, kBs, kBs, kBs);
        CustomFrameHeader h;
        h.blockSize = kBs;
        auto bw = beginCustomFrame(h);
        writeLpcSubframe(bw, seq.data(), kBs, 16, 12, 8, {256, -128});
        finishCustomFrame(b, bw);
        MemorySource p(b.data(), b.size());
        auto meta = probeFlacMeta(p);
        REQUIRE(meta.ok());
        std::vector<std::int16_t> outL(kBs, 0);
        std::int16_t* dst[1]{outL.data()};
        MemorySource src(b.data(), b.size());
        REQUIRE(decodeFlac(src, meta.value(), kBs, dst, nullptr, 1, 0u).ok());
        for (std::size_t i = 0; i < static_cast<std::size_t>(kBs); ++i)
            CHECK(outL[i] == static_cast<std::int16_t>(seq[i]));
    }

    for (const std::uint32_t method : {0u, 1u})
    {
        std::vector<std::int32_t> zeros(kBs, 0);
        auto b = makeFlacHeader(44100, 1, 16, kBs, kBs, kBs);
        CustomFrameHeader h;
        h.blockSize = kBs;
        auto bw = beginCustomFrame(h);
        writeFixedSubframe(bw, zeros.data(), kBs, 16, 0, method, 0u, true, 0);
        finishCustomFrame(b, bw);
        MemorySource p(b.data(), b.size());
        auto meta = probeFlacMeta(p);
        REQUIRE(meta.ok());
        std::vector<std::int16_t> outL(kBs, 0);
        std::int16_t* dst[1]{outL.data()};
        MemorySource src(b.data(), b.size());
        REQUIRE(decodeFlac(src, meta.value(), kBs, dst, nullptr, 1, 0u).ok());
        for (const std::int16_t s : outL)
            CHECK(s == 0);
    }

    {
        std::array<std::int32_t, kBs> shifted{};
        for (std::size_t i = 0; i < static_cast<std::size_t>(kBs); ++i)
            shifted[i] = seq[i] / 8;

        auto b = makeFlacHeader(44100, 1, 16, kBs, kBs, kBs);
        CustomFrameHeader h;
        h.blockSize = kBs;
        auto bw = beginCustomFrame(h);
        writeFixedSubframe(bw, shifted.data(), kBs, 16, 1, 0u, 0u, false, -1, 3);
        finishCustomFrame(b, bw);
        MemorySource p(b.data(), b.size());
        auto meta = probeFlacMeta(p);
        REQUIRE(meta.ok());
        std::vector<std::int16_t> outL(kBs, 0);
        std::int16_t* dst[1]{outL.data()};
        MemorySource src(b.data(), b.size());
        REQUIRE(decodeFlac(src, meta.value(), kBs, dst, nullptr, 1, 0u).ok());
        for (std::size_t i = 0; i < static_cast<std::size_t>(kBs); ++i)
            CHECK(outL[i] == static_cast<std::int16_t>(seq[i]));
    }

    std::array<std::int32_t, kBs> left{}, right{};
    for (std::size_t i = 0; i < static_cast<std::size_t>(kBs); ++i)
    {
        left[i] = static_cast<std::int32_t>(i) * 101 - 500;
        right[i] = static_cast<std::int32_t>(i) * -73 + 300;
    }
    for (const int chAssign : {8, 9, 10})
    {
        std::array<std::int32_t, kBs> s0{}, s1{};
        for (std::size_t i = 0; i < static_cast<std::size_t>(kBs); ++i)
        {
            const std::int64_t l = left[i];
            const std::int64_t r = right[i];
            const std::int64_t side = l - r;
            if (chAssign == 8)
            {
                s0[i] = static_cast<std::int32_t>(l);
                s1[i] = static_cast<std::int32_t>(side);
            }
            else if (chAssign == 9)
            {
                s0[i] = static_cast<std::int32_t>(side);
                s1[i] = static_cast<std::int32_t>(r);
            }
            else
            {
                s0[i] = static_cast<std::int32_t>(((l + r) - (side & 1LL)) / 2LL);
                s1[i] = static_cast<std::int32_t>(side);
            }
        }
        auto b = makeFlacHeader(44100, 2, 16, kBs, kBs, kBs);
        CustomFrameHeader h;
        h.blockSize = kBs;
        h.chAssign = chAssign;
        auto bw = beginCustomFrame(h);
        writeFixedSubframe(bw, s0.data(), kBs, 16 + (chAssign == 9 ? 1 : 0), 1);
        writeFixedSubframe(bw, s1.data(), kBs, 16 + (chAssign != 9 ? 1 : 0), 1);
        finishCustomFrame(b, bw);

        MemorySource p(b.data(), b.size());
        auto meta = probeFlacMeta(p);
        REQUIRE(meta.ok());
        std::vector<std::int16_t> outL(kBs, 0), outR(kBs, 0);
        std::int16_t* dst[2]{outL.data(), outR.data()};
        MemorySource src(b.data(), b.size());
        auto res = decodeFlac(src, meta.value(), kBs, dst, nullptr, 2, 0u);
        INFO("chAssign=" << chAssign);
        REQUIRE(res.ok());
        for (std::size_t i = 0; i < static_cast<std::size_t>(kBs); ++i)
        {
            CHECK(outL[i] == static_cast<std::int16_t>(left[i]));
            CHECK(outR[i] == static_cast<std::int16_t>(right[i]));
        }
    }

    const std::vector<std::int32_t> pos2e9{1000000000, 1000000000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    const std::vector<std::int32_t> neg2e9{-1000000000, -1000000000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    const std::pair<int, const char*> overflowCases[] = {
        {8, "left-side overflow"},
        {9, "right-side overflow"},
        {10, "mid-side overflow"},
    };
    for (const auto& [chAssign, needle] : overflowCases)
    {
        auto b = makeFlacHeader(44100, 2, 24, kBs, kBs, kBs);
        CustomFrameHeader h;
        h.blockSize = kBs;
        h.ssCode = 6;
        h.chAssign = chAssign;
        auto bw = beginCustomFrame(h);
        writeFixed1FromResiduals(bw, 24 + (chAssign == 9 ? 1 : 0), 0, pos2e9);
        writeFixed1FromResiduals(bw, 24 + (chAssign != 9 ? 1 : 0), 0, chAssign == 8 ? neg2e9 : pos2e9);
        finishCustomFrame(b, bw);
        MemorySource p(b.data(), b.size());
        auto meta = probeFlacMeta(p);
        REQUIRE(meta.ok());
        std::vector<float> outL(kBs, 0.0f), outR(kBs, 0.0f);
        float* dst[2]{outL.data(), outR.data()};
        MemorySource src(b.data(), b.size());
        auto res = decodeFlac(src, meta.value(), kBs, nullptr, dst, 2, 0u);
        REQUIRE_FALSE(res.ok());
        CHECK(res.error().detail.find(needle) != std::string::npos);
    }

    auto checkBadSubframe = [&](auto&& emit)
    {
        auto b = makeFlacHeader(44100, 1, 16, kBs, kBs, kBs);
        CustomFrameHeader h;
        h.blockSize = kBs;
        auto bw = beginCustomFrame(h);
        emit(bw);
        finishCustomFrame(b, bw);
        MemorySource p(b.data(), b.size());
        auto meta = probeFlacMeta(p);
        REQUIRE(meta.ok());
        std::vector<std::int16_t> outL(kBs, 0);
        std::int16_t* dst[1]{outL.data()};
        MemorySource src(b.data(), b.size());
        CHECK_FALSE(decodeFlac(src, meta.value(), kBs, dst, nullptr, 1, 0u).ok());
    };
    checkBadSubframe([](flactest::detail::BitWriter& bw) { bw.writeBits(8, 0x80u); });
    checkBadSubframe([](flactest::detail::BitWriter& bw) { bw.writeBits(8, 0x04u); });
    checkBadSubframe(
        [](flactest::detail::BitWriter& bw)
        {
            bw.writeBits(8, static_cast<std::uint32_t>(32 << 1));
            bw.writeSignedBits(16, 0);
            bw.writeBits(4, 15u);
            bw.writeSignedBits(5, 0);
        });
    checkBadSubframe(
        [](flactest::detail::BitWriter& bw)
        {
            bw.writeBits(8, static_cast<std::uint32_t>(32 << 1));
            bw.writeSignedBits(16, 0);
            bw.writeBits(4, 7u);
            bw.writeSignedBits(5, -1);
        });
    checkBadSubframe(
        [&](flactest::detail::BitWriter& bw)
        {
            const std::vector<std::int32_t> overflowRes{1000000000, 1000000000, 1000000000, 0, 0, 0, 0, 0,
                                                        0,          0,          0,          0, 0, 0, 0};
            writeFixed1FromResiduals(bw, 16, 0, overflowRes);
        });
    checkBadSubframe([&](flactest::detail::BitWriter& bw) { writeFixed1FromResiduals(bw, 16, 0, pos2e9, 1); });
    checkBadSubframe(
        [](flactest::detail::BitWriter& bw)
        {
            bw.writeBits(8, static_cast<std::uint32_t>(8 << 1));
            bw.writeBits(2, 2u);
            bw.writeBits(4, 0u);
        });
    checkBadSubframe(
        [](flactest::detail::BitWriter& bw)
        {
            bw.writeBits(8, static_cast<std::uint32_t>(8 << 1));
            bw.writeBits(2, 0u);
            bw.writeBits(4, 5u);
        });
    checkBadSubframe(
        [](flactest::detail::BitWriter& bw)
        {
            bw.writeBits(8, static_cast<std::uint32_t>(10 << 1));
            bw.writeSignedBits(16, 0);
            bw.writeSignedBits(16, 0);
            bw.writeBits(2, 0u);
            bw.writeBits(4, 4u);
        });
}

TEST_CASE("cov1.flac: cancel flag, progress callbacks, maxMemoryBytes, and dynamic truncation",
          "[cov1][services][flac]")
{
    constexpr int kFrames = 128;
    std::vector<std::int32_t> l(kFrames), r(kFrames);
    for (int i = 0; i < kFrames; ++i)
    {
        l[static_cast<std::size_t>(i)] = (i * 123) % 20000 - 10000;
        r[static_cast<std::size_t>(i)] = (i * -89) % 20000 + 5000;
    }
    flactest::FlacSpec spec;
    spec.sampleRate = 44100;
    spec.channels = 2;
    spec.bitsPerSample = 16;
    spec.blockSize = 32;
    spec.mode = flactest::SubframeMode::Fixed2;
    const auto bytes = flactest::encodeFlac(spec, {l, r});

    MemorySource p(bytes.data(), bytes.size());
    auto metaRes = probeFlacMeta(p);
    REQUIRE(metaRes.ok());
    const auto& meta = metaRes.value();

    {
        std::atomic<bool> cancel{true};
        std::vector<std::int16_t> outL(kFrames), outR(kFrames);
        std::int16_t* dst[2]{outL.data(), outR.data()};
        MemorySource src(bytes.data(), bytes.size());
        auto res = decodeFlac(src, meta, kFrames, dst, nullptr, 2, 0u, &cancel);
        REQUIRE_FALSE(res.ok());
        CHECK(res.error().message == "Cancelled");
    }

    {
        std::atomic<float> progress{0.0f};
        std::vector<std::int16_t> outL(kFrames), outR(kFrames);
        std::int16_t* dst[2]{outL.data(), outR.data()};
        MemorySource src(bytes.data(), bytes.size());
        auto res = decodeFlac(src, meta, kFrames, dst, nullptr, 2, 0u, nullptr, &progress, 0.5);
        REQUIRE(res.ok());
        CHECK(static_cast<double>(progress.load()) == Catch::Approx(0.5).margin(1e-6));
    }
    {
        std::atomic<float> progress{0.0f};
        std::vector<std::int16_t> out16[2];
        std::vector<float> outF[2];
        MemorySource src(bytes.data(), bytes.size());
        auto res = decodeFlacDynamic(src, meta, 0, 0, 2, true, out16, outF, 0u, nullptr, &progress, 0.8);
        REQUIRE(res.ok());
        CHECK(progress.load() > 0.0f);
        CHECK(static_cast<double>(progress.load()) == Catch::Approx(0.8).margin(0.05));
    }

    {
        std::vector<std::int16_t> out16[2];
        std::vector<float> outF[2];
        MemorySource src(bytes.data(), bytes.size());
        auto res = decodeFlacDynamic(src, meta, 0, 128, 2, true, out16, outF, 0u);
        REQUIRE_FALSE(res.ok());
        CHECK(res.error().detail.find("limit") != std::string::npos);
    }
    {
        std::vector<std::int16_t> out16[2];
        std::vector<float> outF[2];
        MemorySource src(bytes.data(), bytes.size());
        auto res = decodeFlacDynamic(src, meta, 0, 256, 2, false, out16, outF, 0u);
        REQUIRE_FALSE(res.ok());
        CHECK(res.error().detail.find("limit") != std::string::npos);
    }

    {
        std::vector<std::int16_t> out16[2];
        std::vector<float> outF[2];
        MemorySource src(bytes.data(), bytes.size());
        auto res = decodeFlacDynamic(src, meta, 50, 0, 2, true, out16, outF, 0u);
        REQUIRE(res.ok());
        CHECK(res.value().decodedFrames == 50);
        CHECK(out16[0].size() == 50u);
        CHECK(out16[1].size() == 50u);
    }

    {
        std::vector<std::int16_t> outL(kFrames * 2), outR(kFrames * 2);
        std::int16_t* dst[2]{outL.data(), outR.data()};
        MemorySource src(bytes.data(), bytes.size());
        auto res = decodeFlac(src, meta, kFrames * 2, dst, nullptr, 2, 0u);
        REQUIRE(res.ok());
        CHECK(res.value().decodedFrames == kFrames);
        CHECK(res.value().truncated);
    }

    for (std::size_t cut = static_cast<std::size_t>(meta.info.dataOffset) + 1; cut < bytes.size(); cut += 7)
    {
        MemorySource src(bytes.data(), cut);
        std::vector<std::int16_t> outL(kFrames), outR(kFrames);
        std::int16_t* dst[2]{outL.data(), outR.data()};
        auto res = decodeFlac(src, meta, kFrames, dst, nullptr, 2, 0u);
        CHECK((! res.ok() || res.value().truncated));
    }
}

// =============================================================================
// 2. ValueTreeCodec
// =============================================================================

TEST_CASE("cov1.vt: INT64_MIN/MAX, all Var types, varToJson, typeName, splitSuffix, and base64",
          "[cov1][services][interop]")
{
    vt::Node root;
    root.type = "Root";
    root.props = {
        {"void", vt::Var{}},
        {"undef",
         []()
         {
             vt::Var x;
             x.t = vt::Var::T::Undefined;
             return x;
         }()},
        {"i32", vt::Var::ofInt(std::numeric_limits<std::int32_t>::min())},
        {"imin", vt::Var::ofInt64(std::numeric_limits<std::int64_t>::min())},
        {"imax", vt::Var::ofInt64(std::numeric_limits<std::int64_t>::max())},
        {"neg1", vt::Var::ofInt64(-1)},
        {"t", vt::Var::ofBool(true)},
        {"f", vt::Var::ofBool(false)},
        {"dbl", vt::Var::ofDouble(-3.25)},
        {"inf", vt::Var::ofDouble(std::numeric_limits<double>::infinity())},
        {"str", vt::Var::ofString("a\"b\\c\x01\n")},
        {"raw",
         []()
         {
             auto v = vt::Var::ofString("no-nul");
             v.unterminated = true;
             return v;
         }()},
        {"bin", vt::Var::ofBinary(bytesOf({0x00, 0x01, 0x7f, 0xff}))},
        {"arr", vt::Var::ofArray({vt::Var::ofInt(1), vt::Var::ofBool(true), vt::Var::ofArray({})})},
    };
    const auto encoded = vt::encodeTree(root);
    auto decoded = vt::decodeTree(encoded);
    REQUIRE(decoded.ok());
    CHECK(decoded.value().props.size() == root.props.size());
    REQUIRE(decoded.value().prop("imin") != nullptr);
    REQUIRE(decoded.value().prop("imax") != nullptr);
    REQUIRE(decoded.value().prop("neg1") != nullptr);
    REQUIRE(decoded.value().prop("i32") != nullptr);
    REQUIRE(decoded.value().prop("undef") != nullptr);
    REQUIRE(decoded.value().prop("raw") != nullptr);
    CHECK(decoded.value().prop("imin")->i == std::numeric_limits<std::int64_t>::min());
    CHECK(decoded.value().prop("imax")->i == std::numeric_limits<std::int64_t>::max());
    CHECK(decoded.value().prop("neg1")->i == -1);
    CHECK(decoded.value().prop("i32")->i == std::numeric_limits<std::int32_t>::min());
    CHECK(decoded.value().prop("undef")->t == vt::Var::T::Undefined);
    CHECK(decoded.value().prop("raw")->unterminated);
    CHECK(decoded.value().prop("missing") == nullptr);
    CHECK(vt::encodeTree(decoded.value()) == encoded);

    const auto container = vt::writeContainer(root);
    std::size_t inflatedBytes = 0;
    auto fromCont = vt::readContainer(container, {}, nullptr, &inflatedBytes);
    REQUIRE(fromCont.ok());
    CHECK(inflatedBytes == encoded.size());
    REQUIRE(fromCont.value().prop("imin") != nullptr);
    CHECK(fromCont.value().prop("imin")->i == std::numeric_limits<std::int64_t>::min());

    CHECK(vt::varToJson(vt::Var{}) == "{\"void\":null}");
    CHECK(vt::varToJson(*root.prop("undef")) == "{\"undefined\":null}");
    CHECK(vt::varToJson(*root.prop("i32")) == "{\"int\":-2147483648}");
    CHECK(vt::varToJson(*root.prop("imin")) == "{\"int64\":\"-9223372036854775808\"}");
    CHECK(vt::varToJson(*root.prop("t")) == "{\"bool\":true}");
    CHECK(vt::varToJson(*root.prop("f")) == "{\"bool\":false}");
    CHECK(vt::varToJson(*root.prop("dbl")) == "{\"double\":-3.25}");
    CHECK(vt::varToJson(*root.prop("inf")).find("\"inf\"") != std::string::npos);
    CHECK(vt::varToJson(*root.prop("str")) == "{\"string\":\"a\\\"b\\\\c\\u0001\\u000a\"}");
    CHECK(vt::varToJson(*root.prop("raw")) == "{\"rawString\":\"no-nul\"}");
    CHECK(vt::varToJson(*root.prop("bin")) == "{\"binary\":\"AAF//w==\"}");
    CHECK(vt::varToJson(*root.prop("arr")) == "{\"array\":[{\"int\":1},{\"bool\":true},{\"array\":[]}]}");

    CHECK(vt::typeName(vt::Var::T::Void) == "void");
    CHECK(vt::typeName(vt::Var::T::Int) == "int");
    CHECK(vt::typeName(vt::Var::T::True) == "bool");
    CHECK(vt::typeName(vt::Var::T::False) == "bool");
    CHECK(vt::typeName(vt::Var::T::Double) == "double");
    CHECK(vt::typeName(vt::Var::T::String) == "string");
    CHECK(vt::typeName(vt::Var::T::Int64) == "int64");
    CHECK(vt::typeName(vt::Var::T::Array) == "array");
    CHECK(vt::typeName(vt::Var::T::Binary) == "binary");
    CHECK(vt::typeName(vt::Var::T::Undefined) == "undefined");
    CHECK(vt::typeName(static_cast<vt::Var::T>(99)) == "?");

    CHECK(vt::splitSuffix("Scene123456789") == std::pair<std::string_view, std::optional<int>>{"Scene", 123456789});
    CHECK(vt::splitSuffix("Scene1234567890").second == std::nullopt);
    CHECK(vt::splitSuffix("").second == std::nullopt);

    CHECK(vt::toBase64({}) == "");
    CHECK(vt::fromBase64("") == std::vector<std::byte>{});
    for (const std::vector<std::byte>& sample : {bytesOf({0x41}), bytesOf({0x41, 0x42}), bytesOf({0x41, 0x42, 0x43})})
    {
        const auto enc = vt::toBase64(sample);
        auto dec = vt::fromBase64(" \t\r\n" + enc + " ");
        REQUIRE(dec.has_value());
        CHECK(dec.value() == sample);
    }
    CHECK_FALSE(vt::fromBase64("AA!A").has_value());
    CHECK_FALSE(vt::fromBase64("AA=A").has_value());
    CHECK_FALSE(vt::fromBase64("A").has_value());
}

TEST_CASE("cov1.vt: zlib trailing garbage, deflate errors, header checks, and Adler-32", "[cov1][services][interop]")
{
    CHECK(vt::deflateZlib(vt::asBytes("hello"), 42).empty());
    CHECK(vt::deflateZlib(vt::asBytes("hello"), -5).empty());

    const auto zEmpty = vt::deflateZlib({}, 6);
    REQUIRE_FALSE(zEmpty.empty());
    auto infEmpty = vt::inflateZlib(zEmpty, 1024);
    REQUIRE(infEmpty.ok());
    CHECK(infEmpty.value().empty());

    std::vector<std::byte> large(100000);
    for (std::size_t i = 0; i < large.size(); ++i)
        large[i] = static_cast<std::byte>((i * 37u + 13u) & 0xFFu);
    std::uint32_t refA = 1u;
    std::uint32_t refB = 0u;
    for (const std::byte x : large)
    {
        refA = (refA + static_cast<std::uint8_t>(x)) % 65521u;
        refB = (refB + refA) % 65521u;
    }
    CHECK(vt::adler32(large) == ((refB << 16) | refA));
    CHECK(vt::adler32(vt::asBytes("Wikipedia")) == 0x11E60398u);

    const auto zLarge = vt::deflateZlib(large, 6);
    auto infLarge = vt::inflateZlib(zLarge, large.size());
    REQUIRE(infLarge.ok());
    CHECK(infLarge.value() == large);
    CHECK_FALSE(vt::inflateZlib(zLarge, large.size() - 1).ok());

    {
        auto trailing = vt::deflateZlib(vt::asBytes("hello world"), 6);
        trailing.push_back(std::byte{0x00});
        CHECK_FALSE(vt::inflateZlib(trailing, 1024).ok());
        trailing.push_back(std::byte{0xde});
        trailing.push_back(std::byte{0xad});
        CHECK_FALSE(vt::inflateZlib(trailing, 1024).ok());
    }
    {
        vt::Node n;
        n.type = "T";
        auto c = vt::writeContainer(n);
        c.push_back(std::byte{0x01});
        CHECK_FALSE(vt::readContainer(c).ok());
    }

    CHECK_FALSE(vt::readContainer(vt::asBytes("nope1234")).ok());
    CHECK_FALSE(vt::inflateZlib({}, 1024).ok());
    CHECK_FALSE(vt::inflateZlib(bytesOf({0x78, 0x01, 0x03, 0x00, 0x00}), 1024).ok());
    CHECK_FALSE(vt::inflateZlib(bytesOf({0x79, 0x18, 0x00, 0x00, 0x00, 0x00}), 1024).ok());
    CHECK_FALSE(vt::inflateZlib(bytesOf({0x88, 0x1c, 0x00, 0x00, 0x00, 0x00}), 1024).ok());
    CHECK_FALSE(vt::inflateZlib(bytesOf({0x78, 0x02, 0x00, 0x00, 0x00, 0x00}), 1024).ok());
    CHECK_FALSE(vt::inflateZlib(bytesOf({0x78, 0xbb, 0x00, 0x00, 0x00, 0x00}), 1024).ok());

    auto valid = vt::deflateZlib(vt::asBytes("payload for zlib corruption tests"), 6);
    REQUIRE(valid.size() > 10u);
    CHECK_FALSE(vt::inflateZlib(std::span(valid).first(valid.size() - 1), 1024).ok());
    auto badBody = valid;
    badBody[4] ^= std::byte{0xFF};
    CHECK_FALSE(vt::inflateZlib(badBody, 1024).ok());
    auto badAdler = valid;
    badAdler.back() ^= std::byte{0x01};
    CHECK_FALSE(vt::inflateZlib(badAdler, 1024).ok());
}

TEST_CASE("cov1.vt: Reader EOF, compressed ints, counts, cstr, depth, and var type errors", "[cov1][services][interop]")
{
    CHECK_FALSE(vt::decodeTree({}).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'N', 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'N', 0, 0x04, 1, 2})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'N', 0, 0x05, 0, 0, 0, 0, 0})).ok());

    {
        vt::DecodeInfo info;
        auto r = vt::decodeTree(bytesOf({'E', 0, 0x02, 0x00, 0x00, 0x80}), {}, &info);
        REQUIRE(r.ok());
        CHECK(info.nonMinimalInts == 2u);
    }

    vt::Limits lim;
    lim.maxChildren = 2;
    lim.maxString = 3;
    lim.maxDepth = 2;
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 0x81, 1, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 3, 'a', 0, 0, 'b', 0, 0, 'c', 0, 0, 0}), lim).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 10, 'a', 0, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 0, 0x81, 1})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 0, 1, 3, 'C', 0, 0, 0, 'C', 0, 0, 0, 'C', 0, 0, 0}), lim).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 0, 1, 5, 'C', 0, 0, 0})).ok());

    CHECK_FALSE(vt::decodeTree(bytesOf({'A', 'B', 'C'})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'A', 'B', 'C', 'D', 0, 0, 0}), lim).ok());

    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'k', 0, 0x81, 1, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'k', 0, 1, 50, 1, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'k', 0, 1, 4, 1, 0, 0, 0, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'k', 0, 1, 2, 2, 0, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'k', 0, 1, 2, 3, 0, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'k', 0, 1, 8, 4, 0, 0, 0, 0, 0, 0, 0, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'k', 0, 1, 8, 6, 0, 0, 0, 0, 0, 0, 0, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'k', 0, 1, 2, 9, 0, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'k', 0, 1, 6, 5, 'a', 'b', 'c', 'd', 'e', 0, 0}), lim).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'k', 0, 1, 1, 42, 0})).ok());

    {
        auto nested = vt::Var::ofArray({vt::Var::ofArray({vt::Var::ofArray({})})});
        vt::Node n;
        n.type = "A";
        n.props = {{"x", nested}};
        auto r = vt::decodeTree(vt::encodeTree(n), lim);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().message.find("arrays nested") != std::string::npos);
    }
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'a', 0, 1, 3, 7, 0x81, 1, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'a', 0, 1, 5, 7, 1, 3, 0, 0, 0, 0}), lim).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'a', 0, 1, 4, 7, 1, 1, 0x02, 0})).ok());
    CHECK_FALSE(vt::decodeTree(bytesOf({'E', 0, 1, 1, 'a', 0, 1, 3, 7, 0, 99, 0})).ok());
}

// =============================================================================
// 3. ModelCodec
// =============================================================================

TEST_CASE("cov1.modelcodec: sanitizeProject repairs locks, clamps volumes/length, and validates all enums",
          "[cov1][services][codec]")
{
    {
        auto p = model::newProject();
        store::DecodeReport report;
        store::sanitizeProject(*p, report);
        CHECK(report.warnings.empty());
    }

    {
        auto p = model::newProject();
        auto& pat = p->scenes[0].patterns[0];
        pat.length = 0;
        pat.cells[2][3].trig = static_cast<model::Trig>(99);
        pat.locks = {
            {.step = 4,
             .track = 1,
             .slot = model::LockSlot::Pan,
             .value = std::numeric_limits<double>::quiet_NaN(),
             .change = static_cast<model::LockChange>(99)},
            {.step = static_cast<std::uint8_t>(base::kStepsPerPattern),
             .track = 0,
             .slot = model::LockSlot::Volume,
             .value = 1.0,
             .change = model::LockChange::Revert},
            {.step = 0,
             .track = static_cast<std::uint8_t>(base::kTracks),
             .slot = model::LockSlot::Volume,
             .value = 1.0,
             .change = model::LockChange::Revert},
            {.step = 0,
             .track = 0,
             .slot = static_cast<model::LockSlot>(model::kLockSlotCount),
             .value = 1.0,
             .change = model::LockChange::Revert},
            {.step = 2, .track = 0, .slot = model::LockSlot::Volume, .value = 10.0, .change = model::LockChange::Hold},
            {.step = 2, .track = 0, .slot = model::LockSlot::Volume, .value = 25.0, .change = model::LockChange::Glide},
        };
        auto& patHi = p->scenes[0].patterns[1];
        patHi.length = base::kStepsPerPattern + 10;

        store::DecodeReport report;
        store::sanitizeProject(*p, report);
        CHECK(pat.length == 1);
        CHECK(patHi.length == base::kStepsPerPattern);
        CHECK(pat.cells[2][3].trig == model::Trig::Off);
        REQUIRE(pat.locks.size() == 2u);
        CHECK(pat.locks[0].step == 2);
        CHECK(pat.locks[0].track == 0);
        CHECK(pat.locks[0].slot == model::LockSlot::Volume);
        CHECK(pat.locks[0].value == Catch::Approx(25.0));
        CHECK(pat.locks[0].change == model::LockChange::Glide);
        CHECK(pat.locks[1].step == 4);
        CHECK(pat.locks[1].track == 1);
        CHECK(pat.locks[1].value == Catch::Approx(0.0));
        CHECK(pat.locks[1].change == model::LockChange::Revert);
        CHECK(hasWarning(report, "scenes[0].patterns[0].length"));
        CHECK(hasWarning(report, "scenes[0].patterns[1].length"));
        CHECK(hasWarning(report, "scenes[0].patterns[0].cells[2][3].trig"));
        CHECK(hasWarning(report, "scenes[0].patterns[0].locks"));
    }

    {
        auto p = model::newProject();
        auto& s = p->settings;
        s.tempo = 5.0;
        s.swing = 99;
        s.masterVolume = -5;
        s.headphoneVolume = 200;
        s.sendTrackVolume = -1;
        s.monitorVolume = 150;
        s.sendBReturnVolume = 300;
        s.currentScene = -1;
        s.currentPattern = 99;
        s.afs.targetRack = 99;
        s.afs.sendTrack = -5;
        s.afs.sendMode = 5;
        s.afs.targetKind = static_cast<model::AfsTargetKind>(99);
        s.afs.routeMode = static_cast<model::AfsRouteMode>(99);

        corruptEffectSlot(p->sendChainSlot(0));
        corruptEffectSlot(p->sendBChainSlot(0));
        corruptEffectSlot(p->masterChainSlot(0));

        auto& bus = p->scenes[0].bus;
        bus.colour = -5;
        bus.volume = 200;
        bus.pan = -100;
        bus.sendA = -2;
        bus.sendB = 140;
        bus.output = static_cast<model::OutputAssign>(99);
        bus.launchMode = static_cast<model::LaunchMode>(99);
        corruptEffectSlot(bus.chainSlot(0));

        auto& tr = p->scenes[0].tracks[0];
        tr.type = static_cast<model::TrackType>(99);
        tr.triggerMode = static_cast<model::TriggerMode>(99);
        tr.muteMode = static_cast<model::MuteMode>(99);
        tr.output = static_cast<model::OutputAssign>(99);
        tr.playback.stretch = static_cast<model::StretchMode>(99);
        tr.ampEnv.attackCurve = static_cast<model::EnvelopeCurve>(99);
        tr.ampEnv.releaseCurve = static_cast<model::EnvelopeCurve>(99);
        tr.lfo.shape = static_cast<model::LfoShape>(99);
        tr.plugin.mark.origin = static_cast<model::PresetOrigin>(99);
        tr.chokeGroup = 9;
        tr.volume = -10;
        tr.pan = 90;
        tr.send.amount = -3;
        tr.send.amountB = 199;
        corruptEffectSlot(tr.chainSlot(0));

        store::DecodeReport report;
        store::sanitizeProject(*p, report);
        CHECK(s.tempo == Catch::Approx(120.0));
        CHECK(s.swing == 75);
        CHECK(s.masterVolume == 0);
        CHECK(s.headphoneVolume == 127);
        CHECK(s.sendTrackVolume == 0);
        CHECK(s.monitorVolume == 127);
        CHECK(s.sendBReturnVolume == 127);
        CHECK(s.currentScene == 0);
        CHECK(s.currentPattern == base::kPatterns - 1);
        CHECK(s.afs.targetRack == base::kRacks - 1);
        CHECK(s.afs.sendTrack == -1);
        CHECK(s.afs.sendMode == 1);
        CHECK(s.afs.targetKind == model::AfsTargetKind::Master);
        CHECK(s.afs.routeMode == model::AfsRouteMode::Off);
        CHECK(bus.colour == -1);
        CHECK(bus.volume == 127);
        CHECK(bus.pan == -64);
        CHECK(bus.sendA == 0);
        CHECK(bus.sendB == 127);
        CHECK(bus.output == model::OutputAssign::Master);
        CHECK(bus.launchMode == model::LaunchMode::Layered);
        CHECK(tr.type == model::TrackType::Sample);
        CHECK(tr.triggerMode == model::TriggerMode::OneShot);
        CHECK(tr.muteMode == model::MuteMode::Sound);
        CHECK(tr.output == model::OutputAssign::Master);
        CHECK(tr.playback.stretch == model::StretchMode::Off);
        CHECK(tr.ampEnv.attackCurve == model::EnvelopeCurve::Linear);
        CHECK(tr.ampEnv.releaseCurve == model::EnvelopeCurve::Linear);
        CHECK(tr.lfo.shape == model::LfoShape::Sine);
        CHECK(tr.plugin.mark.origin == model::PresetOrigin::None);
        CHECK(tr.chokeGroup == 8);
        CHECK(tr.volume == 0);
        CHECK(tr.pan == 64);
        CHECK(tr.send.amount == 0);
        CHECK(tr.send.amountB == 127);
        CHECK(p->sendChainSlot(0).type == model::EffectType::Off);
        CHECK(p->sendChainSlot(0).preset.origin == model::PresetOrigin::None);
        CHECK(p->sendChainSlot(0).plugin.mark.origin == model::PresetOrigin::None);
        CHECK(p->sendChainSlot(0).memory[0].type == model::EffectType::Off);
        CHECK(p->sendChainSlot(0).memory[0].preset.origin == model::PresetOrigin::None);
        CHECK(p->sendBChainSlot(0).type == model::EffectType::Off);
        CHECK(p->masterChainSlot(0).type == model::EffectType::Off);
        CHECK(bus.chainSlot(0).type == model::EffectType::Off);
        CHECK(tr.chainSlot(0).type == model::EffectType::Off);
        CHECK(hasWarning(report, "settings.masterVolume"));
        CHECK(hasWarning(report, "settings.sendBReturnVolume"));
        CHECK(hasWarning(report, "settings.afs.targetKind"));
        CHECK(hasWarning(report, "settings.afs.routeMode"));
        CHECK(hasWarning(report, "scenes[0].bus.launchMode"));
        CHECK(hasWarning(report, "scenes[0].tracks[0].send.amount"));
        CHECK(hasWarning(report, "scenes[0].tracks[0].send.amountB"));
        CHECK(hasWarning(report, "scenes[0].tracks[0].lfo.shape"));
        CHECK(hasWarning(report, "scenes[0].tracks[0].plugin.mark.origin"));
    }

    {
        std::array<std::array<std::int8_t, base::kTracks>, base::kRacks> fxMap{};
        for (auto& row : fxMap)
            row.fill(-1);
        fxMap[0][0] = 0;
        fxMap[1][2] = static_cast<std::int8_t>(base::kMaxActiveTrackChains - 1);
        store::DecodeReport okRep;
        CHECK(store::validateFxMap(fxMap, okRep));
        CHECK(okRep.warnings.empty());

        fxMap[0][1] = 0;
        fxMap[2][0] = static_cast<std::int8_t>(base::kMaxActiveTrackChains);
        fxMap[3][0] = -2;
        store::DecodeReport badRep;
        CHECK_FALSE(store::validateFxMap(fxMap, badRep));
        CHECK(badRep.warnings.size() == 3u);
    }
}

TEST_CASE("cov1.modelcodec: decodeStruct and decodeValue error branches, limits, and caps", "[cov1][services][codec]")
{
    {
        store::DecodeReport report;
        model::Track t;
        store::fromCbor(cbor::Value(42), t, report, "track");
        REQUIRE(report.warnings.size() == 1u);
        CHECK(report.warnings[0] == "track: not a map (kept the defaults)");
    }

    {
        store::DecodeReport report;
        model::Track t;
        store::fromCbor(cbor::Value(cbor::Map{{"badKey", 1}}), t, report, "track");
        REQUIRE(report.warnings.size() == 1u);
        CHECK(report.warnings[0] == "track: a text key (ignored)");
    }

    {
        cbor::Map m;
        for (int tag = 1000; tag < 1261; ++tag)
            m.emplace_back(tag, 1);
        store::DecodeReport report;
        model::Track t;
        store::fromCbor(cbor::Value(m), t, report, "track");
        CHECK(report.unknownFields == 261);
        CHECK(t.unknown.fields.size() == 256u);
        CHECK(report.warnings.size() == 5u);
        CHECK(hasWarning(report, "unknown fields limit reached (256)"));
        t.unknown.fields.emplace_back(9999, cbor::Bytes{});
        const auto reencoded = store::toCbor(t);
        CHECK(reencoded.find(9999) == nullptr);
    }

    {
        cbor::Map m;
        for (int i = 0; i < 250; ++i)
            m.emplace_back("k" + std::to_string(i), i);
        store::DecodeReport report;
        model::Track t;
        store::fromCbor(cbor::Value(m), t, report, "track");
        CHECK(report.warnings.size() == 200u);
    }

    {
        store::DecodeReport report;
        model::ProjectSettings ps;
        store::fromCbor(cbor::Value(cbor::Map{{6, 1}, {7, 0}, {13, "yes"}}), ps, report, "ps");
        CHECK(ps.softLimiter);
        CHECK_FALSE(ps.playArrangement);
        CHECK_FALSE(ps.padStartsSequence);
        REQUIRE(report.warnings.size() == 1u);
        CHECK(report.warnings[0] == "ps.padStartsSequence: not a boolean");
    }

    {
        store::DecodeReport report;
        model::StepCell cell;
        store::fromCbor(cbor::Value(cbor::Map{{1, "bad"}, {2, -1}, {3, 128}}), cell, report, "cell");
        CHECK(cell.trig == model::Trig::Off);
        CHECK(cell.velocity == 127);
        CHECK(cell.offset == 0);
        CHECK(report.warnings.size() == 3u);
        CHECK(hasWarning(report, "cell.trig: not an integer"));
        CHECK(hasWarning(report, "cell.velocity: out of range: -1"));
        CHECK(hasWarning(report, "cell.offset: out of range: 128"));

        store::DecodeReport r2;
        model::StepCell c2;
        store::fromCbor(cbor::Value(cbor::Map{{2, 256}, {3, -129}}), c2, r2, "c2");
        CHECK(c2.velocity == 127);
        CHECK(c2.offset == 0);
        CHECK(r2.warnings.size() == 2u);

        store::DecodeReport r3;
        model::RibbonItem ri;
        store::fromCbor(cbor::Value(cbor::Map{{5, -1}, {6, 70000}}), ri, r3, "ri");
        CHECK(ri.clapId == 0u);
        CHECK(ri.scope == 0u);
        CHECK(r3.warnings.size() == 2u);
    }

    {
        store::DecodeReport report;
        model::StepLock lock;
        store::fromCbor(cbor::Value(cbor::Map{{3, model::kLockSlotCount}, {5, 256}}), lock, report, "lock");
        CHECK(lock.slot == model::LockSlot::Volume);
        CHECK(lock.change == model::LockChange::Revert);
        CHECK(report.warnings.size() == 2u);

        model::StepLock lockFallback;
        store::fromCbor(cbor::Value(cbor::Map{{5, 5}}), lockFallback, report, "lockFallback");
        CHECK(lockFallback.change == model::LockChange::Revert);
        CHECK(report.warnings.size() == 3u);
        CHECK(hasWarning(report, "lockFallback.change: invalid enum value: 5"));

        store::DecodeReport ringReport;
        model::StepLock ringSrc;
        ringSrc.step = 4;
        ringSrc.track = 2;
        ringSrc.slot = model::LockSlot::Fx1P1;
        ringSrc.value = 0.75;
        ringSrc.change = model::LockChange::Ring;
        const cbor::Value ringWire = store::toCbor(ringSrc);
        model::StepLock ringDst;
        store::fromCbor(ringWire, ringDst, ringReport, "ringLock");
        CHECK(ringReport.warnings.empty());
        CHECK(ringDst == ringSrc);
        CHECK(static_cast<std::uint8_t>(ringDst.change) == 3u);

        store::DecodeReport invalidChangeReport;
        model::StepLock invalidHigh;
        store::fromCbor(cbor::Value(cbor::Map{{5, 4}}), invalidHigh, invalidChangeReport, "lock4");
        CHECK(invalidHigh.change == model::LockChange::Revert);
        CHECK(hasWarning(invalidChangeReport, "lock4.change: invalid enum value: 4"));
        model::StepLock invalidNeg;
        store::fromCbor(cbor::Value(cbor::Map{{5, -1}}), invalidNeg, invalidChangeReport, "lockNeg");
        CHECK(invalidNeg.change == model::LockChange::Revert);
        CHECK(hasWarning(invalidChangeReport, "lockNeg.change: out of range: -1"));

        model::Project sanitizedProj;
        auto& sanLocks = sanitizedProj.scenes[0].patterns[0].locks;
        sanLocks.reserve(3);
        sanLocks.push_back(model::StepLock{0, 0, model::LockSlot::Fx1P1, 0.5, model::LockChange::Ring});
        sanLocks.push_back(model::StepLock{1, 0, model::LockSlot::Fx1P1, 0.5, static_cast<model::LockChange>(4)});
        sanLocks.push_back(model::StepLock{2, 0, model::LockSlot::Fx1P1, 0.5, static_cast<model::LockChange>(255)});
        store::DecodeReport sanReport;
        store::sanitizeProject(sanitizedProj, sanReport);
        REQUIRE(sanLocks.size() == 3u);
        CHECK(sanLocks[0].change == model::LockChange::Ring);
        CHECK(sanLocks[1].change == model::LockChange::Revert);
        CHECK(sanLocks[2].change == model::LockChange::Revert);

        model::ProjectSettings ps;
        store::fromCbor(cbor::Value(cbor::Map{{10, 9}, {16, -1}}), ps, report, "ps");
        CHECK(ps.patternQuantize == model::QuantizeUnit::Pattern);
        CHECK(ps.patternScope == model::PatternScope::Global);

        model::Track t;
        store::fromCbor(cbor::Value(cbor::Map{{1, 9}, {15, 99}, {24, cbor::Map{{5, 9}}}}), t, report, "t");
        CHECK(t.type == model::TrackType::Sample);
        CHECK(t.output == model::OutputAssign::Master);
        CHECK(t.lfo.shape == model::LfoShape::Sine);

        model::EffectSlot slot;
        store::fromCbor(cbor::Value(cbor::Map{{1, 99}, {10, cbor::Map{{2, 9}}}}), slot, report, "slot");
        CHECK(slot.type == model::EffectType::Off);
        CHECK(slot.preset.origin == model::PresetOrigin::None);

        model::StepCell sc;
        store::fromCbor(cbor::Value(cbor::Map{{1, 9}}), sc, report, "sc");
        CHECK(sc.trig == model::Trig::Off);
        CHECK(hasWarning(report, "invalid enum value"));
    }

    {
        store::DecodeReport report;
        model::XyFxState xy;
        store::fromCbor(cbor::Value(cbor::Map{{2, std::numeric_limits<double>::quiet_NaN()},
                                              {3, std::numeric_limits<double>::infinity()},
                                              {4, "one"}}),
                        xy, report, "xy");
        CHECK(static_cast<double>(xy.x) == Catch::Approx(0.5));
        CHECK(static_cast<double>(xy.y) == Catch::Approx(0.5));
        CHECK(static_cast<double>(xy.mix) == Catch::Approx(1.0));
        CHECK(report.warnings.size() == 3u);

        model::Track t;
        store::fromCbor(cbor::Value(cbor::Map{{11, 12345}}), t, report, "t");
        CHECK(t.name.empty());
        CHECK(hasWarning(report, "t.name: not text"));
    }

    {
        store::DecodeReport report;
        model::Section sec;
        sec.bpm = 130.0;
        store::fromCbor(cbor::Value(cbor::Map{{4, nullptr}}), sec, report, "sec");
        CHECK_FALSE(sec.bpm.has_value());
        CHECK(report.warnings.empty());

        store::fromCbor(cbor::Value(cbor::Map{{4, 142.5}}), sec, report, "sec");
        REQUIRE(sec.bpm.has_value());
        CHECK(sec.bpm.value() == Catch::Approx(142.5));
        CHECK(store::toCbor(sec).find(4) != nullptr);

        store::fromCbor(cbor::Value(cbor::Map{{4, "fast"}}), sec, report, "sec");
        CHECK(hasWarning(report, "sec.bpm: not a finite number"));
    }

    {
        store::DecodeReport report;
        model::MidiPortSettings mp;
        store::fromCbor(cbor::Value(cbor::Map{{5, 7}}), mp, report, "mp");
        CHECK(hasWarning(report, "mp.channels: not an array"));

        cbor::Array oversized(base::kTracks + 2, 3);
        store::fromCbor(cbor::Value(cbor::Map{{5, oversized}}), mp, report, "mp");
        CHECK(hasWarning(report, "mp.channels: 18 elements, 16 expected"));
        CHECK(mp.channels[0] == 3);
        CHECK(mp.channels[base::kTracks - 1] == 3);
    }

    {
        store::DecodeReport report;
        model::Scene s;
        store::fromCbor(cbor::Value(cbor::Map{{4, cbor::Array{}}}), s, report, "s");
        CHECK(hasWarning(report, "s.tracks: not a map of elements"));

        store::fromCbor(
            cbor::Value(cbor::Map{{4, cbor::Map{{"x", cbor::Map{}}, {-1, cbor::Map{}}, {16, cbor::Map{}}}}}), s, report,
            "s");
        CHECK(hasWarning(report, "s.tracks: element index out of range (ignored)"));
    }

    {
        store::DecodeReport report;
        model::Arrangement arr;
        store::fromCbor(cbor::Value(cbor::Map{{1, cbor::Map{}}}), arr, report, "arr");
        CHECK(hasWarning(report, "arr.sections: not an array"));

        cbor::Array huge(65538, 1);
        model::SliceSettings sl;
        store::fromCbor(cbor::Value(cbor::Map{{4, std::move(huge)}}), sl, report, "sl");
        CHECK(sl.colours.size() == 65536u);
        CHECK(hasWarning(report, "sl.colours: array truncated to 65536 elements"));
    }
}
