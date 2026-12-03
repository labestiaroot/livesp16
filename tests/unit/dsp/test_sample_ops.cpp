// dsp::SampleOps (dsp/SampleOps.h): auto-trim, auto-normalize, zero-crossing snap, offline region edits, and
// transient auto-slice across both SampleStorage::Float32 and SampleStorage::Int16.
#include "dsp/SampleOps.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <vector>

namespace
{
using BufPtr = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;

BufPtr makeSineBuf(std::int64_t frames, int channels, double rate, dsp::SampleStorage storage, float amp,
                   std::int64_t activeStart = 0, std::int64_t activeEnd = -1)
{
    if (activeEnd < 0)
        activeEnd = frames;
    BufPtr b(dsp::allocateSampleBuffer(frames, channels, rate, storage));
    REQUIRE(b);
    for (int c = 0; c < channels; ++c)
    {
        const double freq = c == 0 ? 441.0 : 220.5;
        for (std::int64_t i = 0; i < frames; ++i)
        {
            float v = 0.0f;
            if (i >= activeStart && i < activeEnd)
                v = amp * static_cast<float>(std::sin(2.0 * std::numbers::pi * freq * static_cast<double>(i - activeStart) /
                                                      rate));
            if (storage == dsp::SampleStorage::Int16)
            {
                const long q = std::clamp<long>(std::lround(v * 32768.0f), -32768L, 32767L);
                dsp::writableChannel16(b.get(), c)[i] = static_cast<std::int16_t>(q);
            }
            else
                dsp::writableChannel(b.get(), c)[i] = v;
        }
    }
    return b;
}

BufPtr makeTransientBuf(std::int64_t frames, int channels, double rate, dsp::SampleStorage storage,
                        const std::vector<std::int64_t>& hitFrames, std::int64_t hitLenFrames = 300)
{
    BufPtr b(dsp::allocateSampleBuffer(frames, channels, rate, storage));
    REQUIRE(b);
    for (int c = 0; c < channels; ++c)
    {
        if (storage == dsp::SampleStorage::Int16)
            std::fill_n(dsp::writableChannel16(b.get(), c), frames, std::int16_t {0});
        else
            std::fill_n(dsp::writableChannel(b.get(), c), frames, 0.0f);
    }

    for (const std::int64_t h : hitFrames)
    {
        for (std::int64_t k = 0; k < hitLenFrames && h + k < frames; ++k)
        {
            const float env = 1.0f - static_cast<float>(k) / static_cast<float>(hitLenFrames);
            const float v = 0.85f * env * static_cast<float>(std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(k) / rate));
            for (int c = 0; c < channels; ++c)
            {
                if (storage == dsp::SampleStorage::Int16)
                {
                    const long q = std::clamp<long>(std::lround(v * 32768.0f), -32768L, 32767L);
                    dsp::writableChannel16(b.get(), c)[h + k] = static_cast<std::int16_t>(q);
                }
                else
                    dsp::writableChannel(b.get(), c)[h + k] = v;
            }
        }
    }
    return b;
}
} // namespace

TEST_CASE("sample ops: snapToZeroCrossing parity on Int16 and Float32", "[dsp][ops]")
{
    for (const auto storage : {dsp::SampleStorage::Int16, dsp::SampleStorage::Float32})
    {
        INFO("storage=" << (storage == dsp::SampleStorage::Int16 ? "Int16" : "Float32"));
        BufPtr mono(dsp::allocateSampleBuffer(100, 1, 44100.0, storage));
        REQUIRE(mono);
        for (int i = 0; i < 100; ++i)
        {
            const float v = i < 40 ? -0.5f : 0.5f;
            if (storage == dsp::SampleStorage::Int16)
                dsp::writableChannel16(mono.get(), 0)[i] = static_cast<std::int16_t>(v * 32767.0f);
            else
                dsp::writableChannel(mono.get(), 0)[i] = v;
        }
        CHECK(dsp::snapToZeroCrossing(*mono, 36, 10) == 40);
        CHECK(dsp::snapToZeroCrossing(*mono, 45, 10) == 40);
        CHECK(dsp::snapToZeroCrossing(*mono, 20, 5) == 20); // no crossing inside [15..25]

        // Stereo mean crossing.
        BufPtr stereo(dsp::allocateSampleBuffer(100, 2, 44100.0, storage));
        REQUIRE(stereo);
        for (int i = 0; i < 100; ++i)
        {
            const float l = i < 60 ? -0.4f : 0.6f;
            const float r = i < 60 ? -0.2f : 0.4f;
            if (storage == dsp::SampleStorage::Int16)
            {
                dsp::writableChannel16(stereo.get(), 0)[i] = static_cast<std::int16_t>(l * 32767.0f);
                dsp::writableChannel16(stereo.get(), 1)[i] = static_cast<std::int16_t>(r * 32767.0f);
            }
            else
            {
                dsp::writableChannel(stereo.get(), 0)[i] = l;
                dsp::writableChannel(stereo.get(), 1)[i] = r;
            }
        }
        CHECK(dsp::snapToZeroCrossing(*stereo, 57, 10) == 60);
    }

    // Single-frame and NaN safety.
    BufPtr tiny(dsp::allocateSampleBuffer(1, 1, 44100.0, dsp::SampleStorage::Float32));
    CHECK(dsp::snapToZeroCrossing(*tiny, 0, 10) == 0);
    BufPtr nanBuf(dsp::allocateSampleBuffer(10, 1, 44100.0, dsp::SampleStorage::Float32));
    float* p = dsp::writableChannel(nanBuf.get(), 0);
    p[0] = std::numeric_limits<float>::quiet_NaN();
    for (int i = 1; i <= 5; ++i)
        p[i] = -0.2f;
    p[6] = 0.2f;
    CHECK(dsp::snapToZeroCrossing(*nanBuf, 4, 5) == 6);
}

TEST_CASE("sample ops: autoTrimBounds trims silence below -48 dB and leaves silent buffers untouched", "[dsp][ops]")
{
    for (const auto storage : {dsp::SampleStorage::Int16, dsp::SampleStorage::Float32})
    {
        for (const int ch : {1, 2})
        {
            INFO("storage=" << (storage == dsp::SampleStorage::Int16 ? "Int16" : "Float32") << " ch=" << ch);
            auto b = makeSineBuf(8820, ch, 44100.0, storage, 0.5f, 2000, 6000);
            const auto bounds = dsp::autoTrimBounds(*b, -48.0f, true);
            CHECK(bounds.trimmed);
            CHECK(bounds.start >= 1780);
            CHECK(bounds.start <= 2100);
            CHECK(bounds.end >= 5995);
            CHECK(bounds.end <= 6221);
            CHECK(bounds.end > bounds.start);

            // Silent buffer: safely untouched.
            BufPtr silent(dsp::allocateSampleBuffer(1024, ch, 44100.0, storage));
            const auto sb = dsp::autoTrimBounds(*silent, -48.0f, true);
            CHECK_FALSE(sb.trimmed);
            CHECK(sb.start == 0);
            CHECK(sb.end == 1024);
        }
    }
    BufPtr empty(dsp::allocateSampleBuffer(0, 1, 44100.0, dsp::SampleStorage::Float32));
    const auto eb = dsp::autoTrimBounds(*empty);
    CHECK_FALSE(eb.trimmed);
    CHECK(eb.start == 0);
    CHECK(eb.end == 0);
}

TEST_CASE("sample ops: computeNormalizeGain and cloneNormalized target -0.3 dBFS safely", "[dsp][ops]")
{
    const float targetAmp = std::pow(10.0f, -0.3f / 20.0f);
    for (const auto storage : {dsp::SampleStorage::Int16, dsp::SampleStorage::Float32})
    {
        auto b = makeSineBuf(2000, 2, 44100.0, storage, 0.25f);
        const float g = dsp::computeNormalizeGain(*b, -0.3f);
        CHECK(g == Catch::Approx(targetAmp / 0.25f).epsilon(0.01));

        BufPtr norm(dsp::cloneNormalized(*b, -0.3f));
        REQUIRE(norm);
        CHECK(norm->storage == storage);
        CHECK(norm->frames == b->frames);
        CHECK(norm->channels == b->channels);
        float peak = 0.0f;
        for (int c = 0; c < norm->channels; ++c)
            for (std::int64_t i = 0; i < norm->frames; ++i)
                peak = std::max(peak, std::abs(norm->sampleAt(c, i)));
        CHECK(peak == Catch::Approx(targetAmp).margin(2e-4f));

        // Silent buffer: gain == 1.0f.
        BufPtr silent(dsp::allocateSampleBuffer(256, 1, 44100.0, storage));
        CHECK(dsp::computeNormalizeGain(*silent, -0.3f) == 1.0f);
        BufPtr silentClone(dsp::cloneNormalized(*silent, -0.3f));
        REQUIRE(silentClone);
        CHECK(silentClone->sampleAt(0, 10) == 0.0f);
    }
}

TEST_CASE("sample ops: offline region edits (trim, normalizeRegion, fadeIn, fadeOut, reverse) are sample-accurate",
          "[dsp][ops]")
{
    for (const auto storage : {dsp::SampleStorage::Int16, dsp::SampleStorage::Float32})
    {
        INFO("storage=" << (storage == dsp::SampleStorage::Int16 ? "Int16" : "Float32"));
        constexpr std::int64_t kFrames = 100;
        BufPtr src(dsp::allocateSampleBuffer(kFrames, 2, 44100.0, storage));
        REQUIRE(src);
        for (int c = 0; c < 2; ++c)
        {
            for (std::int64_t i = 0; i < kFrames; ++i)
            {
                const float v = (c == 0 ? 1.0f : -1.0f) * (0.1f + 0.002f * static_cast<float>(i));
                if (storage == dsp::SampleStorage::Int16)
                    dsp::writableChannel16(src.get(), c)[i] = static_cast<std::int16_t>(std::lround(v * 32768.0f));
                else
                    dsp::writableChannel(src.get(), c)[i] = v;
            }
        }

        // cloneTrimmed
        BufPtr trimmed(dsp::cloneTrimmed(*src, 20, 70));
        REQUIRE(trimmed);
        CHECK(trimmed->storage == storage);
        CHECK(trimmed->frames == 50);
        for (int c = 0; c < 2; ++c)
            for (std::int64_t i = 0; i < 50; ++i)
                CHECK(trimmed->sampleAt(c, i) == src->sampleAt(c, 20 + i));
        CHECK(dsp::cloneTrimmed(*src, 50, 50) == nullptr);

        // cloneNormalizedRegion: scales [20, 60) only; outside [0, 20) & [60, 100) unchanged.
        BufPtr normReg(dsp::cloneNormalizedRegion(*src, 20, 40, -0.3f));
        REQUIRE(normReg);
        CHECK(normReg->storage == storage);
        for (int c = 0; c < 2; ++c)
        {
            for (std::int64_t i = 0; i < 20; ++i)
                CHECK(normReg->sampleAt(c, i) == src->sampleAt(c, i));
            for (std::int64_t i = 60; i < kFrames; ++i)
                CHECK(normReg->sampleAt(c, i) == src->sampleAt(c, i));
        }
        float regPeak = 0.0f;
        for (int c = 0; c < 2; ++c)
            for (std::int64_t i = 20; i < 60; ++i)
                regPeak = std::max(regPeak, std::abs(normReg->sampleAt(c, i)));
        CHECK(regPeak == Catch::Approx(std::pow(10.0f, -0.3f / 20.0f)).margin(2e-4f));
        CHECK(dsp::cloneNormalizedRegion(*src, 100, 10) == nullptr);

        // cloneFadeIn (linear and raised-cosine)
        for (const bool linear : {false, true})
        {
            BufPtr fi(dsp::cloneFadeIn(*src, 20, 40, linear));
            REQUIRE(fi);
            CHECK(fi->storage == storage);
            CHECK(fi->sampleAt(0, 19) == src->sampleAt(0, 19));
            CHECK(fi->sampleAt(0, 20) == Catch::Approx(0.0f).margin(1e-4f));
            CHECK(fi->sampleAt(0, 59) == Catch::Approx(src->sampleAt(0, 59)).margin(1e-4f));
            CHECK(fi->sampleAt(0, 60) == src->sampleAt(0, 60));
            CHECK(std::abs(fi->sampleAt(0, 40)) < std::abs(src->sampleAt(0, 40)));
        }

        // cloneFadeOut (linear and raised-cosine)
        for (const bool linear : {false, true})
        {
            BufPtr fo(dsp::cloneFadeOut(*src, 20, 40, linear));
            REQUIRE(fo);
            CHECK(fo->storage == storage);
            CHECK(fo->sampleAt(0, 19) == src->sampleAt(0, 19));
            CHECK(fo->sampleAt(0, 20) == Catch::Approx(src->sampleAt(0, 20)).margin(1e-4f));
            CHECK(fo->sampleAt(0, 59) == Catch::Approx(0.0f).margin(1e-4f));
            CHECK(fo->sampleAt(0, 60) == src->sampleAt(0, 60));
        }

        // cloneReversed
        BufPtr rev(dsp::cloneReversed(*src, 20, 40));
        REQUIRE(rev);
        CHECK(rev->storage == storage);
        for (int c = 0; c < 2; ++c)
        {
            for (std::int64_t i = 0; i < 20; ++i)
                CHECK(rev->sampleAt(c, i) == src->sampleAt(c, i));
            for (std::int64_t k = 0; k < 40; ++k)
                CHECK(rev->sampleAt(c, 20 + k) == src->sampleAt(c, 59 - k));
            for (std::int64_t i = 60; i < kFrames; ++i)
                CHECK(rev->sampleAt(c, i) == src->sampleAt(c, i));
        }
        CHECK(dsp::cloneReversed(*src, 10, 0) == nullptr);
    }
}

TEST_CASE("sample ops: detectTransientSlices detects peaks, enforces minGapMs and 64-slice cap", "[dsp][ops]")
{
    for (const auto storage : {dsp::SampleStorage::Int16, dsp::SampleStorage::Float32})
    {
        INFO("storage=" << (storage == dsp::SampleStorage::Int16 ? "Int16" : "Float32"));
        // 2 seconds at 44100 Hz with 4 clear percussive transients at 0.25s, 0.70s, 1.15s, 1.60s.
        const std::vector<std::int64_t> hits {11025, 30870, 50715, 70560};
        auto b = makeTransientBuf(88200, 2, 44100.0, storage, hits, 800);
        const auto slices = dsp::detectTransientSlices(*b, 0.6f, 64, 40, true);
        REQUIRE(slices.size() >= 4);
        CHECK(slices.front() == 0);
        for (std::size_t i = 1; i < slices.size(); ++i)
        {
            CHECK(slices[i] > slices[i - 1]);
            CHECK(slices[i] - slices[i - 1] >= static_cast<std::int64_t>(std::lround(40 * 44.1)));
        }
        for (const std::int64_t hit : hits)
        {
            const bool nearHit = std::any_of(slices.begin(), slices.end(), [hit](std::int64_t s) {
                return std::llabs(s - hit) <= 600;
            });
            CHECK(nearHit);
        }

        // Two bursts separated by 20 ms with minGapMs = 80 ms must not produce two slices within 80 ms.
        auto closeBursts = makeTransientBuf(44100, 1, 44100.0, storage, {10000, 10882}, 250);
        const auto gapSlices = dsp::detectTransientSlices(*closeBursts, 0.7f, 64, 80, false);
        const std::int64_t minGapFrames = static_cast<std::int64_t>(std::lround(80 * 44.1));
        for (std::size_t i = 1; i < gapSlices.size(); ++i)
            CHECK(gapSlices[i] - gapSlices[i - 1] >= minGapFrames);
    }

    // 80 bursts at 55 ms intervals: capped strictly at <= 64 slices (and <= maxSlices).
    std::vector<std::int64_t> manyHits;
    for (int i = 1; i <= 80; ++i)
        manyHits.push_back(static_cast<std::int64_t>(i) * 2425); // ~55 ms apart
    auto dense = makeTransientBuf(200000, 1, 44100.0, dsp::SampleStorage::Float32, manyHits, 250);
    const auto capped64 = dsp::detectTransientSlices(*dense, 0.9f, 64, 40, false);
    CHECK(capped64.size() <= 64);
    CHECK(capped64.size() > 16);
    const auto capped12 = dsp::detectTransientSlices(*dense, 0.9f, 12, 40, false);
    CHECK(capped12.size() <= 12);

    // Silent buffer returns {0}; empty buffer returns {}.
    BufPtr silent(dsp::allocateSampleBuffer(8000, 1, 44100.0, dsp::SampleStorage::Float32));
    CHECK(dsp::detectTransientSlices(*silent, 0.5f) == std::vector<std::int64_t> {0});
    BufPtr empty(dsp::allocateSampleBuffer(0, 1, 44100.0, dsp::SampleStorage::Float32));
    CHECK(dsp::detectTransientSlices(*empty, 0.5f).empty());
}
