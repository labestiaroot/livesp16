// Forensic Boundary Fuzzing & Disk-Immutability Suite for FLAC (AudioFile::probeAudio / Decoder::decode).
// Covers corrupt FLAC STREAMINFO bitstreams: minBlock < 16, maxBlock < minBlock, bits != 16 && bits != 24,
// rate == 0 || rate > 192000, blockType != 0, blockLen != 34, minFrame > maxFrame, OOM sample-count bomb,
// and byte-identical disk immutability on failed file probes/decodes.
#include "services/library/AudioFile.h"
#include "services/library/Decoder.h"

#include <catch2/catch_test_macros.hpp>
#include <juce_audio_formats/juce_audio_formats.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using namespace services::library;

namespace
{
// Build a minimal 42-byte FLAC header + STREAMINFO block with configurable fields.
std::vector<unsigned char> makeRawFlacHeader(std::uint8_t blockType, std::uint32_t blockLen, std::uint16_t minBlock,
                                             std::uint16_t maxBlock, std::uint32_t minFrame, std::uint32_t maxFrame,
                                             std::uint32_t sampleRate, int channels, int bitsPerSample,
                                             std::uint64_t totalSamples)
{
    std::vector<unsigned char> buf(42, 0);
    buf[0] = 'f';
    buf[1] = 'L';
    buf[2] = 'a';
    buf[3] = 'C';
    buf[4] = static_cast<unsigned char>(0x80u | (blockType & 0x7Fu)); // last-metadata-block flag + type
    buf[5] = static_cast<unsigned char>((blockLen >> 16) & 0xFFu);
    buf[6] = static_cast<unsigned char>((blockLen >> 8) & 0xFFu);
    buf[7] = static_cast<unsigned char>(blockLen & 0xFFu);

    unsigned char* si = buf.data() + 8;
    si[0] = static_cast<unsigned char>((minBlock >> 8) & 0xFFu);
    si[1] = static_cast<unsigned char>(minBlock & 0xFFu);
    si[2] = static_cast<unsigned char>((maxBlock >> 8) & 0xFFu);
    si[3] = static_cast<unsigned char>(maxBlock & 0xFFu);

    si[4] = static_cast<unsigned char>((minFrame >> 16) & 0xFFu);
    si[5] = static_cast<unsigned char>((minFrame >> 8) & 0xFFu);
    si[6] = static_cast<unsigned char>(minFrame & 0xFFu);
    si[7] = static_cast<unsigned char>((maxFrame >> 16) & 0xFFu);
    si[8] = static_cast<unsigned char>((maxFrame >> 8) & 0xFFu);
    si[9] = static_cast<unsigned char>(maxFrame & 0xFFu);

    const std::uint32_t chMinus1 = static_cast<std::uint32_t>(channels - 1) & 0x07u;
    const std::uint32_t bpsMinus1 = static_cast<std::uint32_t>(bitsPerSample - 1) & 0x1Fu;
    si[10] = static_cast<unsigned char>((sampleRate >> 12) & 0xFFu);
    si[11] = static_cast<unsigned char>((sampleRate >> 4) & 0xFFu);
    si[12] = static_cast<unsigned char>(((sampleRate & 0x0Fu) << 4) | (chMinus1 << 1) | ((bpsMinus1 >> 4) & 0x01u));
    si[13] = static_cast<unsigned char>(((bpsMinus1 & 0x0Fu) << 4) |
                                        static_cast<std::uint32_t>((totalSamples >> 32) & 0x0Fu));
    si[14] = static_cast<unsigned char>((totalSamples >> 24) & 0xFFu);
    si[15] = static_cast<unsigned char>((totalSamples >> 16) & 0xFFu);
    si[16] = static_cast<unsigned char>((totalSamples >> 8) & 0xFFu);
    si[17] = static_cast<unsigned char>(totalSamples & 0xFFu);
    return buf;
}

std::string readRawBytes(const juce::File& f)
{
    juce::MemoryBlock mb;
    if (! f.loadFileAsData(mb))
        return {};
    return std::string(static_cast<const char*>(mb.getData()), mb.getSize());
}
} // namespace

TEST_CASE("library: FLAC boundary fuzz rejects invalid block/frame/bits/rate/type/len and OOM bombs cleanly",
          "[library][fuzz][flac]")
{
    // Baseline valid synthetic STREAMINFO header parses cleanly in probeAudio
    {
        const auto okHdr = makeRawFlacHeader(0, 34, 4096, 4096, 16, 8192, 44100, 2, 16, 4096);
        juce::MemoryInputStream in(okHdr.data(), okHdr.size(), false);
        const auto r = probeAudio(in);
        REQUIRE(r.ok());
        CHECK(r.value().container == AudioContainer::Flac);
        CHECK(r.value().channels == 2);
        CHECK(r.value().bitsPerSample == 16);
        CHECK(r.value().sampleRate == 44100.0);
        CHECK(r.value().frames == 4096);
    }

    // 1. minBlock < 16 (0 and 15) and maxBlock < minBlock
    for (auto [minB, maxB] : std::vector<std::pair<std::uint16_t, std::uint16_t>>{{0, 4096}, {15, 4096}, {4096, 2048}})
    {
        const auto h = makeRawFlacHeader(0, 34, minB, maxB, 0, 0, 44100, 2, 16, 1024);
        juce::MemoryInputStream in(h.data(), h.size(), false);
        CHECK_FALSE(probeAudio(in).ok());
        juce::MemoryInputStream decIn(h.data(), h.size(), false);
        DecodeReport report;
        CHECK_FALSE(Decoder::decode(decIn, 44100.0, report, {}).ok());
    }

    // 2. bits != 16 && bits != 24 (8, 12, 20, 32)
    for (int badBits : {8, 12, 20, 32})
    {
        const auto h = makeRawFlacHeader(0, 34, 4096, 4096, 0, 0, 44100, 2, badBits, 1024);
        juce::MemoryInputStream in(h.data(), h.size(), false);
        CHECK_FALSE(probeAudio(in).ok());
        juce::MemoryInputStream decIn(h.data(), h.size(), false);
        DecodeReport report;
        CHECK_FALSE(Decoder::decode(decIn, 44100.0, report, {}).ok());
    }

    // 3. rate == 0, rate < 1000, rate > 192000 (192001, 384000)
    for (std::uint32_t badRate : {0u, 500u, 192001u, 384000u})
    {
        const auto h = makeRawFlacHeader(0, 34, 4096, 4096, 0, 0, badRate, 2, 16, 1024);
        juce::MemoryInputStream in(h.data(), h.size(), false);
        CHECK_FALSE(probeAudio(in).ok());
        juce::MemoryInputStream decIn(h.data(), h.size(), false);
        DecodeReport report;
        CHECK_FALSE(Decoder::decode(decIn, 44100.0, report, {}).ok());
    }

    // 4. blockType != 0 (e.g. 1 = PADDING, 4 = VORBIS_COMMENT)
    for (std::uint8_t badType : {std::uint8_t{1}, std::uint8_t{4}, std::uint8_t{127}})
    {
        const auto h = makeRawFlacHeader(badType, 34, 4096, 4096, 0, 0, 44100, 2, 16, 1024);
        juce::MemoryInputStream in(h.data(), h.size(), false);
        CHECK_FALSE(probeAudio(in).ok());
    }

    // 5. blockLen != 34 (0, 33, 35, 1024)
    for (std::uint32_t badLen : {0u, 33u, 35u, 1024u})
    {
        auto h = makeRawFlacHeader(0, badLen, 4096, 4096, 0, 0, 44100, 2, 16, 1024);
        h.resize(std::max<std::size_t>(h.size(), 8 + badLen), 0);
        juce::MemoryInputStream in(h.data(), h.size(), false);
        CHECK_FALSE(probeAudio(in).ok());
    }

    // 6. minFrame > maxFrame (both non-zero)
    {
        const auto h = makeRawFlacHeader(0, 34, 4096, 4096, 4096, 1024, 44100, 2, 16, 1024);
        juce::MemoryInputStream in(h.data(), h.size(), false);
        CHECK_FALSE(probeAudio(in).ok());
    }

    // 7. OOM sample-count bomb (totalSamples > 0x7FFFFFFF and 36-bit max 0xFFFFFFFFF)
    for (std::uint64_t bombSamples : {0x80000000ULL, 0xFFFFFFFFFULL})
    {
        const auto h = makeRawFlacHeader(0, 34, 4096, 4096, 0, 0, 44100, 2, 16, bombSamples);
        juce::MemoryInputStream in(h.data(), h.size(), false);
        CHECK_FALSE(probeAudio(in).ok());
        juce::MemoryInputStream decIn(h.data(), h.size(), false);
        DecodeReport report;
        CHECK_FALSE(Decoder::decode(decIn, 44100.0, report, {}).ok());
    }

    // 8. Disk immutability check on corrupt FLAC file on disk
    {
        const auto tmpDir =
            juce::File(APP_ARTIFACT_DIR)
                .getChildFile("flac-immut-test-" + juce::String(juce::Random::getSystemRandom().nextInt()));
        tmpDir.deleteRecursively();
        tmpDir.createDirectory();
        const auto badFile = tmpDir.getChildFile("bomb.flac");
        const auto bomb = makeRawFlacHeader(0, 34, 8, 4096, 2048, 512, 384000, 2, 32, 0xFFFFFFFFFULL);
        REQUIRE(badFile.replaceWithData(bomb.data(), bomb.size()));
        const auto before = readRawBytes(badFile);

        CHECK_FALSE(probeAudioFile(badFile).ok());
        DecodeReport report;
        CHECK_FALSE(Decoder::decode(badFile, 44100.0, report, {}).ok());

        CHECK(readRawBytes(badFile) == before);
        CHECK(tmpDir.findChildFiles(juce::File::findFiles, true, "*").size() == 1);
        tmpDir.deleteRecursively();
    }
}
