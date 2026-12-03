// dsp::SampleBuffer (dsp/SampleBuffer.h): one aligned allocation, zero padding on both sides, mono aliasing, the
// reference count and the zero-release counter its owner's collector polls.
#include "dsp/SampleBuffer.h"
#include "dsp/StreamRing.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <memory>
#include <vector>

TEST_CASE("sample buffer: channels are 16-byte aligned and padded with zeros", "[dsp][sample]")
{
    for (const int channels : {1, 2})
        for (const std::int64_t frames : {std::int64_t {0}, std::int64_t {1}, std::int64_t {3}, std::int64_t {1000}})
        {
            INFO(channels << " channel(s), " << frames << " frames");
            std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> b(
                dsp::allocateSampleBuffer(frames, channels, 44100.0));
            REQUIRE(b);
            CHECK(b->frames == frames);
            CHECK(b->channels == channels);
            CHECK(b->sampleRate == 44100.0);
            CHECK(b->refs.load() == 0);
            CHECK(dsp::sampleBufferBytes(b.get()) == dsp::sampleBufferBytesFor(frames, channels));
            for (int c = 0; c < channels; ++c)
            {
                CHECK(reinterpret_cast<std::uintptr_t>(b->ch[c]) % 16 == 0);
                float* w = dsp::writableChannel(b.get(), c);
                REQUIRE(w == b->ch[c]);
                for (std::int64_t i = 0; i < frames; ++i)
                    w[i] = 1.0f;
                for (int i = 1; i <= dsp::SampleBuffer::pad; ++i)
                {
                    CHECK(b->ch[c][-i] == 0.0f);
                    CHECK(b->ch[c][frames + i - 1] == 0.0f);
                }
            }
            if (channels == 1)
                CHECK(b->ch[1] == b->ch[0]); // a stereo reader needs no branch
            CHECK(dsp::writableChannel(b.get(), channels) == nullptr);
        }
}

TEST_CASE("sample buffer: impossible sizes are refused", "[dsp][sample]")
{
    CHECK(dsp::allocateSampleBuffer(-1, 1, 44100.0) == nullptr);
    CHECK(dsp::allocateSampleBuffer(10, 0, 44100.0) == nullptr);
    CHECK(dsp::allocateSampleBuffer(10, 3, 44100.0) == nullptr);
    CHECK(dsp::sampleBufferBytesFor(INT64_MAX, 2) == 0);
    dsp::freeSampleBuffer(nullptr); // ignored
}

TEST_CASE("sample buffer: retain / release count, a release to zero bumps the collector counter", "[dsp][sample]")
{
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> b(dsp::allocateSampleBuffer(16, 2, 48000.0));
    REQUIRE(b);
    const auto zeros = dsp::zeroReleaseCount();
    dsp::retain(b.get());
    dsp::retain(b.get());
    CHECK(b->refs.load() == 2);
    dsp::release(b.get());
    CHECK(dsp::zeroReleaseCount() == zeros);
    dsp::release(b.get());
    CHECK(b->refs.load() == 0);
    CHECK(dsp::zeroReleaseCount() == zeros + 1);
    dsp::retain(nullptr); // ignored
    dsp::release(nullptr);
}

TEST_CASE("sample buffer: Int16 storage is 16-byte aligned, zero-padded, mono-aliased, and halves memory",
          "[dsp][sample]")
{
    for (const int channels : {1, 2})
        for (const std::int64_t frames : {std::int64_t {0}, std::int64_t {1}, std::int64_t {3}, std::int64_t {1000}})
        {
            INFO(channels << " channel(s), " << frames << " frames");
            std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> b(
                dsp::allocateSampleBuffer(frames, channels, 44100.0, dsp::SampleStorage::Int16));
            REQUIRE(b);
            CHECK(b->isInt16());
            CHECK(b->storage == dsp::SampleStorage::Int16);
            CHECK(b->ch[0] == nullptr);
            CHECK(b->ch[1] == nullptr);
            CHECK(dsp::writableChannel(b.get(), 0) == nullptr);
            CHECK(dsp::sampleBufferBytes(b.get()) ==
                  dsp::sampleBufferBytesFor(frames, channels, dsp::SampleStorage::Int16));
            for (int c = 0; c < channels; ++c)
            {
                CHECK(reinterpret_cast<std::uintptr_t>(b->ch16[c]) % 16 == 0);
                std::int16_t* w = dsp::writableChannel16(b.get(), c);
                REQUIRE(w == b->ch16[c]);
                for (std::int64_t i = 0; i < frames; ++i)
                    w[i] = static_cast<std::int16_t>(((i * 7919 + c * 101) % 65536) - 32768);
                if (frames >= 3)
                {
                    w[0] = -32768;
                    w[1] = -1;
                    w[2] = 32767;
                }
                for (int i = 1; i <= dsp::SampleBuffer::pad; ++i)
                {
                    CHECK(b->ch16[c][-i] == 0);
                    CHECK(b->ch16[c][frames + i - 1] == 0);
                }
                for (std::int64_t i = 0; i < frames; ++i)
                    CHECK(b->sampleAt(c, i) == static_cast<float>(b->ch16[c][i]) * (1.0f / 32768.0f));
            }
            if (channels == 1)
            {
                CHECK(b->ch16[1] == b->ch16[0]);
                if (frames > 0)
                    CHECK(b->sampleAt(1, 0) == b->sampleAt(0, 0));
            }
            CHECK(dsp::writableChannel16(b.get(), channels) == nullptr);
        }

    for (const int channels : {1, 2})
        for (const std::int64_t frames : {std::int64_t {44100 * 5}, std::int64_t {44100 * 30}})
        {
            const std::size_t i16 = dsp::sampleBufferBytesFor(frames, channels, dsp::SampleStorage::Int16);
            const std::size_t f32 = dsp::sampleBufferBytesFor(frames, channels, dsp::SampleStorage::Float32);
            CHECK(i16 > 0);
            CHECK(static_cast<double>(i16) < static_cast<double>(f32) * 0.55);
        }
}

TEST_CASE("stream ring: pre-roll zero-latency reads, modular wrap-around, underruns, and seek lifecycle",
          "[dsp][stream]")
{
    constexpr float kScale = 1.0f / 32768.0f;

    for (const int channels : {1, 2})
    {
        INFO("channels=" << channels);
        dsp::StreamRing ring;
        ring.prepare(100, channels, 44100.0, 16, 20);
        CHECK(ring.totalFrames() == 100);
        CHECK(ring.preRollFrames() == 16);
        CHECK(ring.ringCapacity() == 32); // rounded up from 20 to power-of-2
        CHECK(ring.channels() == channels);
        CHECK(ring.ringBaseFrame() == 16);

        std::vector<std::int16_t> srcL(100), srcR(100);
        for (int i = 0; i < 100; ++i)
        {
            srcL[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(-32768 + i * 650);
            srcR[static_cast<std::size_t>(i)] = static_cast<std::int16_t>(32767 - i * 640);
        }

        ring.writePreRoll(srcL.data(), channels == 2 ? srcR.data() : nullptr, 10);
        ring.writePreRoll(srcL.data() + 10, channels == 2 ? srcR.data() + 10 : nullptr, 6);

        // Read across negative lead-in [-4 .. 0), pre-roll [0 .. 16), and empty ring [16 .. 20).
        std::vector<float> outL(24, 9.0f), outR(24, 9.0f);
        const int gotPre = ring.readFrames(-4, outL.data(), outR.data(), 24);
        CHECK(gotPre == 16);
        CHECK(ring.underruns() == 1);
        for (int i = 0; i < 4; ++i)
        {
            CHECK(outL[static_cast<std::size_t>(i)] == 0.0f);
            CHECK(outR[static_cast<std::size_t>(i)] == 0.0f);
        }
        for (int i = 0; i < 16; ++i)
        {
            const float expL = static_cast<float>(srcL[static_cast<std::size_t>(i)]) * kScale;
            const float expR = channels == 2 ? static_cast<float>(srcR[static_cast<std::size_t>(i)]) * kScale : expL;
            CHECK(outL[static_cast<std::size_t>(4 + i)] == expL);
            CHECK(outR[static_cast<std::size_t>(4 + i)] == expR);
        }
        for (int i = 20; i < 24; ++i)
        {
            CHECK(outL[static_cast<std::size_t>(i)] == 0.0f);
            CHECK(outR[static_cast<std::size_t>(i)] == 0.0f);
        }

        // Modular wrap-around SPSC streaming across [16 .. 100) using small ring capacity 16.
        ring.prepare(100, channels, 44100.0, 16, 16);
        ring.writePreRoll(srcL.data(), channels == 2 ? srcR.data() : nullptr, 16);
        std::int64_t writeIdx = 16;
        std::int64_t readIdx = 0;
        while (readIdx < 100)
        {
            while (writeIdx < 100 && ring.writableFrames() > 0)
            {
                const std::size_t want = std::min<std::size_t>({7u, ring.writableFrames(),
                                                                static_cast<std::size_t>(100 - writeIdx)});
                const std::size_t wrote = ring.writeChunk(
                    srcL.data() + writeIdx, channels == 2 ? srcR.data() + writeIdx : nullptr, want);
                REQUIRE(wrote == want);
                writeIdx += static_cast<std::int64_t>(wrote);
            }
            float blkL[9] {}, blkR[9] {};
            const int got = ring.readFrames(readIdx, blkL, blkR, 9);
            const int expectedValid = static_cast<int>(std::min<std::int64_t>(9, 100 - readIdx));
            REQUIRE(got == expectedValid);
            for (int k = 0; k < expectedValid; ++k)
            {
                const auto idx = static_cast<std::size_t>(readIdx + k);
                const float expL = static_cast<float>(srcL[idx]) * kScale;
                const float expR = channels == 2 ? static_cast<float>(srcR[idx]) * kScale : expL;
                CHECK(blkL[k] == expL);
                CHECK(blkR[k] == expR);
            }
            for (int k = expectedValid; k < 9; ++k)
            {
                CHECK(blkL[k] == 0.0f);
                CHECK(blkR[k] == 0.0f);
            }
            readIdx += expectedValid;
        }
        CHECK(ring.underruns() == 0);
        CHECK(ring.readFrames(100, outL.data(), outR.data(), 4) == 0);
        CHECK(ring.underruns() == 0);

        // Seek lifecycle: seek-miss discards stale reads, pollSeek + resetAfterSeek resumes exact target.
        ring.requestSeek(60);
        CHECK(ring.readFrames(60, outL.data(), outR.data(), 8) == 0);
        CHECK(ring.underruns() == 1);
        for (int i = 0; i < 8; ++i)
        {
            CHECK(outL[static_cast<std::size_t>(i)] == 0.0f);
            CHECK(outR[static_cast<std::size_t>(i)] == 0.0f);
        }

        std::int64_t seekTarget = 0;
        std::uint64_t seekGen = 0;
        REQUIRE(ring.pollSeek(seekTarget, seekGen));
        CHECK(seekTarget == 60);
        ring.resetAfterSeek(seekTarget, seekGen);
        CHECK_FALSE(ring.pollSeek(seekTarget, seekGen));
        CHECK(ring.ringBaseFrame() == 60);
        CHECK(ring.availableToRead() == 0);

        REQUIRE(ring.writeChunk(srcL.data() + 60, channels == 2 ? srcR.data() + 60 : nullptr, 12) == 12);
        CHECK(ring.readFrames(60, outL.data(), outR.data(), 12) == 12);
        for (int i = 0; i < 12; ++i)
        {
            const float expL = static_cast<float>(srcL[static_cast<std::size_t>(60 + i)]) * kScale;
            const float expR = channels == 2 ? static_cast<float>(srcR[static_cast<std::size_t>(60 + i)]) * kScale : expL;
            CHECK(outL[static_cast<std::size_t>(i)] == expL);
            CHECK(outR[static_cast<std::size_t>(i)] == expR);
        }
    }
}
