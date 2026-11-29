// dsp::SampleBuffer (dsp/SampleBuffer.h): one aligned allocation, zero padding on both sides, mono aliasing, the
// reference count and the zero-release counter its owner's collector polls.
#include "dsp/SampleBuffer.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <memory>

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
