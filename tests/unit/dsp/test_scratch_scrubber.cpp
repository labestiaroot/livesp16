// C28 (dsp::stretch::ScratchScrubber): Velocity & Direct scrub laws, deadband, release hold/spring-back, loop wrap
// & non-loop clamp, Float32 & Int16 mono/stereo buffers, extreme/non-finite fuzzing, and RT zero-alloc over 200 blocks.
#include "dsp/stretch/ScratchScrubber.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

using dsp::stretch::ScratchScrubber;
using dsp::stretch::ScrubLaw;

namespace
{
constexpr double kRate = 44100.0;
constexpr int kBlock = base::kBlockFrames;

struct BufferPtr
{
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> ptr;
    const dsp::SampleBuffer* operator->() const noexcept { return ptr.get(); }
    const dsp::SampleBuffer& operator*() const noexcept { return *ptr; }
};

BufferPtr makeSineBuffer(std::int64_t frames, int channels, dsp::SampleStorage storage, double hzL = 220.0,
                         double hzR = 550.0)
{
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> b(
        dsp::allocateSampleBuffer(frames, channels, kRate, storage));
    REQUIRE(b);
    for (int c = 0; c < channels; ++c)
    {
        const double hz = c == 0 ? hzL : hzR;
        if (storage == dsp::SampleStorage::Int16)
        {
            std::int16_t* w = dsp::writableChannel16(b.get(), c);
            REQUIRE(w != nullptr);
            for (std::int64_t i = 0; i < frames; ++i)
            {
                const double s = 0.6 * std::sin(2.0 * M_PI * hz * static_cast<double>(i) / kRate);
                w[i] = static_cast<std::int16_t>(std::llround(s * 32767.0));
            }
        }
        else
        {
            float* w = dsp::writableChannel(b.get(), c);
            REQUIRE(w != nullptr);
            for (std::int64_t i = 0; i < frames; ++i)
                w[i] = static_cast<float>(0.6 * std::sin(2.0 * M_PI * hz * static_cast<double>(i) / kRate));
        }
    }
    return {std::move(b)};
}

float blockPeak(const float* buf, int n)
{
    float m = 0.0f;
    for (int i = 0; i < n; ++i)
        m = std::max(m, std::fabs(buf[i]));
    return m;
}

bool allFinite(const float* buf, int n)
{
    for (int i = 0; i < n; ++i)
        if (! std::isfinite(buf[i]))
            return false;
    return true;
}
} // namespace

TEST_CASE("ScratchScrubber: Velocity law forward/backward, deadband, hold brake and spring-back", "[dsp][scratch]")
{
    auto buf = makeSineBuffer(44100, 2, dsp::SampleStorage::Float32);
    ScratchScrubber s;
    s.prepare(kRate);
    s.reset(10000.0, 0.0, 44100.0, true);
    REQUIRE(s.active());

    std::array<float, kBlock> outL {}, outR {};

    // Initial touch establishes prevPos01_, then forward swipe produces positive rate and rising position.
    s.updateStrip(0.20f, true, false, ScrubLaw::Velocity);
    s.render(*buf, outL.data(), outR.data(), kBlock);
    const double startPos = s.positionFrames();
    for (int b = 1; b <= 6; ++b)
    {
        s.updateStrip(0.20f + 0.01f * static_cast<float>(b), true, false, ScrubLaw::Velocity);
        s.render(*buf, outL.data(), outR.data(), kBlock);
    }
    CHECK(s.currentRate() > 0.5f);
    CHECK(s.positionFrames() > startPos + 100.0);
    CHECK(blockPeak(outL.data(), kBlock) > 0.1f);

    // Backward swipe produces negative rate and falling position.
    const double peakForwardPos = s.positionFrames();
    for (int b = 1; b <= 10; ++b)
    {
        s.updateStrip(0.26f - 0.015f * static_cast<float>(b), true, false, ScrubLaw::Velocity);
        s.render(*buf, outL.data(), outR.data(), kBlock);
    }
    CHECK(s.currentRate() < -0.5f);
    CHECK(s.positionFrames() < peakForwardPos - 50.0);

    // Stationary deadband (|dPos| < 0.002f) brakes targetRate_ to 0.
    const float heldPos = 0.11f;
    s.updateStrip(heldPos, true, false, ScrubLaw::Velocity);
    s.render(*buf, outL.data(), outR.data(), kBlock);
    for (int b = 0; b < 80; ++b)
    {
        const float jitter = (b % 2 == 0) ? 0.0005f : 0.0f;
        s.updateStrip(heldPos + jitter, true, false, ScrubLaw::Velocity);
        s.render(*buf, outL.data(), outR.data(), kBlock);
    }
    CHECK(std::fabs(s.currentRate()) < 0.05f);

    // Release with hold=true brakes to 0 and fades out click-free.
    s.updateStrip(0.30f, true, true, ScrubLaw::Velocity);
    s.render(*buf, outL.data(), outR.data(), kBlock);
    s.updateStrip(0.38f, true, true, ScrubLaw::Velocity);
    s.render(*buf, outL.data(), outR.data(), kBlock);
    REQUIRE(s.currentRate() > 0.1f);

    float prevMaxStep = 0.0f;
    float lastSample = outL[kBlock - 1];
    for (int b = 0; b < 85; ++b)
    {
        s.updateStrip(0.38f, false, true, ScrubLaw::Velocity);
        s.render(*buf, outL.data(), outR.data(), kBlock);
        for (int i = 0; i < kBlock; ++i)
        {
            prevMaxStep = std::max(prevMaxStep, std::fabs(outL[i] - lastSample));
            lastSample = outL[i];
        }
    }
    CHECK(std::fabs(s.currentRate()) < 0.01f);
    CHECK(blockPeak(outL.data(), kBlock) == 0.0f);
    CHECK(blockPeak(outR.data(), kBlock) == 0.0f);
    CHECK(prevMaxStep < 0.25f); // smooth fade without discontinuous pop

    // Release with hold=false springs smoothly back toward +1.0.
    s.updateStrip(0.38f, true, false, ScrubLaw::Velocity);
    s.render(*buf, outL.data(), outR.data(), kBlock);
    s.updateStrip(0.20f, true, false, ScrubLaw::Velocity); // push negative first
    s.render(*buf, outL.data(), outR.data(), kBlock);
    REQUIRE(s.currentRate() < 0.0f);

    double posBeforeRelease = s.positionFrames();
    for (int b = 0; b < 90; ++b)
    {
        s.updateStrip(0.20f, false, false, ScrubLaw::Velocity);
        s.render(*buf, outL.data(), outR.data(), kBlock);
    }
    CHECK(s.currentRate() == Catch::Approx(1.0f).margin(0.01f));
    CHECK(s.positionFrames() > posBeforeRelease + 2000.0);
    CHECK(blockPeak(outL.data(), kBlock) > 0.1f);
}

TEST_CASE("ScratchScrubber: Direct law linear position tracking across region", "[dsp][scratch]")
{
    auto buf = makeSineBuffer(40000, 1, dsp::SampleStorage::Float32);
    ScratchScrubber s;
    s.prepare(kRate);
    const double regStart = 4000.0;
    const double regEnd = 24000.0; // span = 20000
    s.reset(regStart, regStart, regEnd, false);

    std::array<float, kBlock> outL {}, outR {};
    for (const float target01 : {0.25f, 0.75f, 0.10f})
    {
        for (int b = 0; b < 300; ++b)
        {
            s.updateStrip(target01, true, false, ScrubLaw::Direct);
            s.render(*buf, outL.data(), outR.data(), kBlock);
        }
        const double expected = regStart + static_cast<double>(target01) * (regEnd - regStart);
        CHECK(s.positionFrames() == Catch::Approx(expected).margin(5.0));
    }
}

TEST_CASE("ScratchScrubber: loop wrap, non-loop clamp, and Float32/Int16 mono/stereo rendering", "[dsp][scratch]")
{
    // Loop wrap forward & backward.
    {
        auto buf = makeSineBuffer(20000, 1, dsp::SampleStorage::Float32);
        ScratchScrubber s;
        s.prepare(kRate);
        s.reset(19500.0, 1000.0, 2000.0, true); // wraps to [1000, 2000)
        CHECK(s.positionFrames() >= 1000.0);
        CHECK(s.positionFrames() < 2000.0);

        std::array<float, kBlock> outL {}, outR {};
        s.reset(1950.0, 1000.0, 2000.0, true);
        for (int b = 0; b < 30; ++b)
        {
            s.updateStrip(0.5f, false, false, ScrubLaw::Velocity); // +1.0 forward past 2000
            s.render(*buf, outL.data(), outR.data(), kBlock);
            CHECK(s.positionFrames() >= 1000.0);
            CHECK(s.positionFrames() < 2000.0);
        }

        // Backward scrub below 1000 wraps back near 2000.
        s.reset(1020.0, 1000.0, 2000.0, true);
        s.updateStrip(0.8f, true, false, ScrubLaw::Velocity);
        s.render(*buf, outL.data(), outR.data(), kBlock);
        for (int b = 1; b <= 12; ++b)
        {
            s.updateStrip(0.8f - 0.05f * static_cast<float>(b), true, false, ScrubLaw::Velocity);
            s.render(*buf, outL.data(), outR.data(), kBlock);
            CHECK(s.positionFrames() >= 1000.0);
            CHECK(s.positionFrames() < 2000.0);
        }
    }

    // Non-loop clamp at region boundaries.
    {
        auto buf = makeSineBuffer(10000, 1, dsp::SampleStorage::Float32);
        ScratchScrubber s;
        s.prepare(kRate);
        s.reset(1950.0, 1000.0, 2000.0, false);
        std::array<float, kBlock> outL {}, outR {};
        for (int b = 0; b < 40; ++b)
        {
            s.updateStrip(0.0f, false, false, ScrubLaw::Velocity);
            s.render(*buf, outL.data(), outR.data(), kBlock);
        }
        CHECK(s.positionFrames() == Catch::Approx(1999.0));

        s.reset(1020.0, 1000.0, 2000.0, false);
        s.updateStrip(0.9f, true, false, ScrubLaw::Velocity);
        s.render(*buf, outL.data(), outR.data(), kBlock);
        for (int b = 1; b <= 15; ++b)
        {
            s.updateStrip(0.9f - 0.05f * static_cast<float>(b), true, false, ScrubLaw::Velocity);
            s.render(*buf, outL.data(), outR.data(), kBlock);
        }
        CHECK(s.positionFrames() == Catch::Approx(1000.0));
    }

    // Both Float32 and Int16, mono and stereo.
    for (const auto storage : {dsp::SampleStorage::Float32, dsp::SampleStorage::Int16})
    {
        INFO("storage " << static_cast<int>(storage));
        // Mono: outL == outR and audible.
        auto mono = makeSineBuffer(44100, 1, storage, 330.0, 330.0);
        ScratchScrubber sm;
        sm.prepare(kRate);
        sm.reset(5000.0, 0.0, 44100.0, true);
        std::array<float, kBlock> l {}, r {};
        for (int b = 0; b < 10; ++b)
        {
            sm.updateStrip(0.0f, false, false, ScrubLaw::Velocity);
            sm.render(*mono, l.data(), r.data(), kBlock);
        }
        CHECK(blockPeak(l.data(), kBlock) > 0.1f);
        for (int i = 0; i < kBlock; ++i)
            CHECK(l[i] == r[i]);

        // Stereo: distinct channels (220 Hz on L, 880 Hz on R).
        auto stereo = makeSineBuffer(44100, 2, storage, 220.0, 880.0);
        ScratchScrubber ss;
        ss.prepare(kRate);
        ss.reset(5000.0, 0.0, 44100.0, true);
        for (int b = 0; b < 10; ++b)
        {
            ss.updateStrip(0.0f, false, false, ScrubLaw::Velocity);
            ss.render(*stereo, l.data(), r.data(), kBlock);
        }
        CHECK(blockPeak(l.data(), kBlock) > 0.1f);
        CHECK(blockPeak(r.data(), kBlock) > 0.1f);
        float maxChanDiff = 0.0f;
        for (int i = 0; i < kBlock; ++i)
            maxChanDiff = std::max(maxChanDiff, std::fabs(l[i] - r[i]));
        CHECK(maxChanDiff > 0.1f);
    }
}

TEST_CASE("ScratchScrubber: extreme sweeps, non-finite inputs, and RT zero-alloc over 200 blocks", "[dsp][scratch][rt]")
{
    auto buf = makeSineBuffer(44100, 2, dsp::SampleStorage::Int16);
    ScratchScrubber s;
    s.prepare(kRate);
    s.reset(22050.0, 0.0, 44100.0, true);

    std::array<float, kBlock> outL {}, outR {};
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    const std::size_t violationsBefore = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 200; ++b)
        {
            const float pos = (b % 2 == 0) ? 0.0f : 1.0f;
            const ScrubLaw law = (b % 3 == 0) ? ScrubLaw::Direct : ScrubLaw::Velocity;
            s.updateStrip(pos, true, (b % 5 == 0), law);
            s.render(*buf, outL.data(), outR.data(), kBlock);
            REQUIRE(allFinite(outL.data(), kBlock));
            REQUIRE(allFinite(outR.data(), kBlock));
            REQUIRE(std::isfinite(s.positionFrames()));
            REQUIRE(std::isfinite(s.currentRate()));
        }

        // Non-finite inputs must never poison state or output.
        for (const float bad : {qnan, pinf, ninf, -10.0f, 10.0f})
        {
            s.updateStrip(bad, true, false, ScrubLaw::Velocity);
            s.render(*buf, outL.data(), outR.data(), kBlock);
            s.updateStrip(bad, true, false, ScrubLaw::Direct);
            s.render(*buf, outL.data(), outR.data(), kBlock);
            REQUIRE(allFinite(outL.data(), kBlock));
            REQUIRE(allFinite(outR.data(), kBlock));
            REQUIRE(std::isfinite(s.positionFrames()));
            REQUIRE(std::isfinite(s.currentRate()));
        }
    }
    CHECK(base::rt::violationCount() == violationsBefore);
}
