// SPEC-DSP-03: FLAC probe/decode (16/24-bit) & adversarial fuzzing on corrupt/truncated FLAC headers.
#include "services/library/AudioFile.h"
#include "services/library/Decoder.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace services::library;

namespace
{
juce::MemoryBlock encodeFlac(int channels, double rate, int bits, int frames)
{
    juce::MemoryBlock mb;
    juce::FlacAudioFormat flac;
    auto* stream = new juce::MemoryOutputStream(mb, false);
    std::unique_ptr<juce::AudioFormatWriter> writer(
        flac.createWriterFor(stream, rate, static_cast<unsigned int>(channels), bits, {}, 5));
    REQUIRE(writer != nullptr);

    juce::AudioBuffer<float> buf(channels, frames);
    for (int c = 0; c < channels; ++c)
    {
        float* p = buf.getWritePointer(c);
        for (int i = 0; i < frames; ++i)
            p[i] = 0.5f * std::sin(2.0f * 3.14159265f * (220.0f + 110.0f * static_cast<float>(c)) *
                                   static_cast<float>(i) / static_cast<float>(rate));
    }
    REQUIRE(writer->writeFromAudioSampleBuffer(buf, 0, frames));
    writer.reset();
    return mb;
}
} // namespace

TEST_CASE("library: FLAC probe and decode 16/24-bit streams accurately and reject corrupt headers",
          "[library][fuzz][dsp03]")
{
    CHECK(isAudioFileName("kick.flac"));
    CHECK(isAudioFileName("SNARE.FLAC"));

    for (int bits : {16, 24})
    {
        const auto mb = encodeFlac(2, 44100.0, bits, 4096);
        REQUIRE(mb.getSize() > 42);

        juce::MemoryInputStream probeStream(mb.getData(), mb.getSize(), false);
        const auto info = probeAudio(probeStream);
        REQUIRE(info.ok());
        CHECK(info.value().container == AudioContainer::Flac);
        CHECK(info.value().channels == 2);
        CHECK(info.value().bitsPerSample == bits);
        CHECK(info.value().sampleRate == 44100.0);
        CHECK(info.value().frames == 4096);

        juce::MemoryInputStream decStream(mb.getData(), mb.getSize(), false);
        DecodeReport report;
        const auto dec = Decoder::decode(decStream, 44100.0, report, {});
        REQUIRE(dec.ok());
        REQUIRE(dec.value().buffer != nullptr);
        CHECK(dec.value().buffer->channels == 2);
        CHECK(dec.value().buffer->frames == 4096);
        float peak = 0.0f;
        for (int i = 0; i < 4096; ++i)
            peak = std::max(peak, std::fabs(dec.value().buffer->ch[0][i]));
        CHECK(peak > 0.45f);
    }

    // Adversarial FLAC fuzzing: truncated header, bad STREAMINFO block length, 0 frames, > 2 channels, OOM bits
    {
        const std::vector<unsigned char> tiny{'f', 'L', 'a', 'C', 0, 0, 0, 10};
        juce::MemoryInputStream in(tiny.data(), tiny.size(), false);
        CHECK_FALSE(probeAudio(in).ok());
    }
    {
        auto mb = encodeFlac(1, 44100.0, 16, 512);
        auto* bytes = static_cast<unsigned char*>(mb.getData());
        // Corrupt STREAMINFO channels to 4 (unsupported > 2)
        bytes[20] = static_cast<unsigned char>((bytes[20] & ~0x0Eu) | (3u << 1));
        juce::MemoryInputStream in(mb.getData(), mb.getSize(), false);
        CHECK_FALSE(probeAudio(in).ok());
    }
    {
        auto mb = encodeFlac(1, 44100.0, 16, 512);
        auto* bytes = static_cast<unsigned char*>(mb.getData());
        // Zero total sample count
        bytes[21] &= 0xF0u;
        bytes[22] = bytes[23] = bytes[24] = bytes[25] = 0;
        juce::MemoryInputStream in(mb.getData(), mb.getSize(), false);
        CHECK_FALSE(probeAudio(in).ok());
    }
    {
        // Corrupt metadata block length (> file size) and OOM DecodeOptions::limitBytes -> Decoder::decode rejects
        auto mb = encodeFlac(2, 44100.0, 16, 4096);
        DecodeReport report;
        DecodeOptions oomOpts;
        oomOpts.limitBytes = 1024;
        juce::MemoryInputStream oomIn(mb.getData(), mb.getSize(), false);
        CHECK_FALSE(Decoder::decode(oomIn, 44100.0, report, oomOpts).ok());

        auto* bytes = static_cast<unsigned char*>(mb.getData());
        bytes[5] = 0xFFu; // declare metadata blockLen > actual stream size
        bytes[6] = 0xFFu;
        juce::MemoryInputStream badIn(mb.getData(), 64, false);
        CHECK_FALSE(Decoder::decode(badIn, 44100.0, report, {}).ok());
    }
}
