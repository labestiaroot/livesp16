// PR-E1E2 SoD QA (P0-2E / P2-5): Decoder anti-OOM and StockZip zip-bomb guards. Every case links
// against the compiled production APIs (Decoder, probeAudio, readZip/writeZip) and asserts runtime
// behaviour; no source file is read as text.
#include "FlacTestEncoder.h"
#include "LibraryTestAudio.h"

#include "services/interop/sp16/StockZip.h"
#include "services/library/Decoder.h"

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
using namespace services::library;
using namespace services::interop::sp16;

base::Result<DecodedAudio> decodeBytes(const std::vector<unsigned char>& bytes, double rate, DecodeReport& report,
                                       const DecodeOptions& options = {})
{
    MemorySource in(bytes.data(), bytes.size());
    return Decoder::decode(in, rate, report, options);
}

std::vector<std::byte> bytesOf(std::string_view s)
{
    const auto b = std::as_bytes(std::span(s.data(), s.size()));
    return {b.begin(), b.end()};
}

std::vector<std::byte> noiseBytes(std::size_t n, unsigned seed)
{
    std::vector<std::byte> out(n);
    for (auto& b : out)
    {
        seed = seed * 1103515245u + 12345u;
        b = static_cast<std::byte>(seed >> 24);
    }
    return out;
}

// Byte offset of the first `tag` in `b`, or b.size() when absent.
std::size_t findTag(const std::vector<unsigned char>& b, const char* tag)
{
    for (std::size_t i = 0; i + 4 <= b.size(); ++i)
        if (b[i] == static_cast<unsigned char>(tag[0]) && b[i + 1] == static_cast<unsigned char>(tag[1]) &&
            b[i + 2] == static_cast<unsigned char>(tag[2]) && b[i + 3] == static_cast<unsigned char>(tag[3]))
            return i;
    return b.size();
}

void putLe32(std::vector<unsigned char>& b, std::size_t at, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        b[at + static_cast<std::size_t>(i)] = static_cast<unsigned char>((v >> (8 * i)) & 0xffu);
}

void putLe32Bytes(std::vector<std::byte>& b, std::size_t at, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        b[at + static_cast<std::size_t>(i)] = static_cast<std::byte>((v >> (8 * i)) & 0xffu);
}

// Byte offset of the last central-directory signature (PK 0x01 0x02), or b.size() when absent.
std::size_t findCentral(const std::vector<std::byte>& b)
{
    for (std::size_t i = b.size(); i >= 4; --i)
    {
        const std::size_t at = i - 4;
        if (b[at] == std::byte{0x50} && b[at + 1] == std::byte{0x4b} && b[at + 2] == std::byte{0x01} &&
            b[at + 3] == std::byte{0x02})
            return at;
        if (at == 0)
            break;
    }
    return b.size();
}
} // namespace

TEST_CASE("pr-e1e2 decoder: a bogus huge data size decodes only the present audio, never OOMs", "[pr-e1e2][decoder]")
{
    libtest::Spec s;
    s.channels = 1;
    s.encoding = PcmEncoding::S16;
    s.rate = 44100;
    const std::vector<std::vector<float>> src{libtest::sine(512, 440, 44100, 0.5)};
    const auto good = libtest::encode(s, src);

    // The header claims ~256 MiB of S16 mono (134M frames, far above the 2^24 cap) while the file holds 512.
    auto huge = good;
    const std::size_t dataAt = findTag(huge, "data");
    REQUIRE(dataAt != huge.size());
    putLe32(huge, dataAt + 4, 0x10000000u);
    {
        DecodeReport report;
        auto r = decodeBytes(huge, 44100, report);
        REQUIRE(r.ok()); // clamped to the present bytes: truncated, frames == 512, no giant allocation
        CHECK(r.value().buffer->frames == 512);
        CHECK(report.truncated);
    }

    // The streamed/open-ended form (0xFFFFFFFF) likewise decodes only what is there.
    auto open = good;
    putLe32(open, dataAt + 4, 0xFFFFFFFFu);
    {
        DecodeReport report;
        auto r = decodeBytes(open, 44100, report);
        REQUIRE(r.ok());
        CHECK(r.value().buffer->frames == 512);
    }
}

TEST_CASE("pr-e1e2 decoder: FLAC claiming a huge totalSamples is clamped to the present frames", "[pr-e1e2][decoder]")
{
    flactest::FlacSpec spec;
    spec.sampleRate = 44100;
    spec.channels = 1;
    spec.bitsPerSample = 16;
    spec.blockSize = 200;
    spec.mode = flactest::SubframeMode::Fixed2;
    std::vector<std::int32_t> mono(600, 1000);
    auto bytes = flactest::encodeFlac(spec, {mono});
    REQUIRE(bytes.size() > 26);

    // STREAMINFO packed field lives at file offset 18 (8 bytes, big-endian): keep the top 28 bits
    // (rate/channels/depth) and set the low 36-bit totalSamples to its maximum (68B frames).
    std::uint64_t packed = 0;
    for (int i = 0; i < 8; ++i)
        packed = (packed << 8) | bytes[18 + static_cast<std::size_t>(i)];
    packed |= 0xFFFFFFFFFULL;
    for (int i = 7; i >= 0; --i)
    {
        bytes[18 + static_cast<std::size_t>(i)] = static_cast<unsigned char>(packed & 0xffu);
        packed >>= 8;
    }

    DecodeReport report;
    auto r = decodeBytes(bytes, 44100, report);
    // Either the probe clamps to the present frames (truncated) or the stream is refused; both must
    // return promptly without allocating gigabytes. A regression (pre-allocating the claimed size) OOMs here.
    if (r.ok())
    {
        // The synthetic stream holds one 4096-frame FLAC block: decode exactly what is present,
        // far below the bogus 2^36-1 totalSamples header claim.
        CHECK(r.value().buffer->frames == 4096);
        CHECK(r.value().buffer->frames < std::int64_t{0xFFFFFFFFFLL});
        CHECK(report.truncated);
    }
    else
    {
        CHECK_FALSE(r.error().message.empty());
    }
}

TEST_CASE("pr-e1e2 decoder: limitBytes refuses before allocating; the default limit stays bounded",
          "[pr-e1e2][decoder]")
{
    libtest::Spec s;
    s.channels = 2;
    s.encoding = PcmEncoding::S16;
    s.rate = 44100;
    const std::vector<std::vector<float>> src{libtest::sine(256, 220, 44100, 0.5),
                                              libtest::sine(256, 330, 44100, 0.5)};
    const auto bytes = libtest::encode(s, src);

    {
        DecodeOptions o;
        o.limitBytes = 64; // far below the ~1 KiB this decode needs
        DecodeReport report;
        auto r = decodeBytes(bytes, 44100, report, o);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().message == Decoder::kNoMemory);
    }
    {
        DecodeReport report; // limitBytes == 0: the 256 MiB absolute ceiling applies, this tiny file loads
        auto r = decodeBytes(bytes, 44100, report);
        REQUIRE(r.ok());
        CHECK(r.value().buffer->frames == 256);
    }
    {
        DecodeOptions o; // maxSeconds narrows the decode instead of allocating the whole file
        o.maxSeconds = 0.001;
        DecodeReport report;
        auto r = decodeBytes(bytes, 44100, report, o);
        REQUIRE(r.ok());
        CHECK(report.partial);
        CHECK(r.value().buffer->frames <= 256);
    }
}

TEST_CASE("pr-e1e2 decoder: invalid loop points are cleared, valid ones are kept", "[pr-e1e2][decoder]")
{
    const std::vector<std::vector<float>> src{libtest::sine(1000, 100, 44100, 0.5)};
    auto decodeWithLoop = [&](std::int64_t start, std::int64_t end) {
        libtest::Spec s;
        s.loopStart = start;
        s.loopEnd = end;
        DecodeReport report;
        auto r = decodeBytes(libtest::encode(s, src), 44100, report);
        return r;
    };

    {
        auto r = decodeWithLoop(100, 900);
        REQUIRE(r.ok());
        CHECK(r.value().loopStart == 100);
        CHECK(r.value().loopEnd == 900);
    }
    for (const auto& [badStart, badEnd] : {std::pair<std::int64_t, std::int64_t>{900, 100}, // start >= end
                                           {400, 400}, // empty
                                           {10, 5000}, // end past the 1000 present frames
                                           {-5, 100}}) // negative start
    {
        INFO("loop " << badStart << ".." << badEnd);
        auto r = decodeWithLoop(badStart, badEnd);
        REQUIRE(r.ok());
        CHECK_FALSE(r.value().loopStart.has_value());
        CHECK_FALSE(r.value().loopEnd.has_value());
    }
}

TEST_CASE("pr-e1e2 zip: the 64 MiB per-entry cap is enforced without allocating", "[pr-e1e2][zip]")
{
    CHECK(kMaxEntryBytes == std::size_t{64} * 1024u * 1024u);
    CHECK(kInflateChunkBytes == std::size_t{64} * 1024u);

    const std::vector<ZipEntry> in{{"a.prj", bytesOf("tree-bytes"), 0}};
    auto z = writeZip(in);
    REQUIRE(z.ok());
    {
        const std::span<const std::byte> view(z.value().data(), z.value().size());
        auto back = readZip(view, kMaxEntryBytes);
        REQUIRE(back.ok());
        REQUIRE(back.value().size() == 1);
        CHECK(back.value()[0].data == in[0].data);
    }

    // A central directory claiming one byte over the cap is refused before any inflation buffer exists.
    // (A regression that pre-allocates the claimed size would try to allocate 64 MiB+ here.)
    for (int level : {0, 1})
    {
        INFO("level " << level);
        const std::vector<ZipEntry> one{{"kick.wav", noiseBytes(512, 7), level}};
        auto zz = writeZip(one);
        REQUIRE(zz.ok());
        const std::size_t central = findCentral(zz.value());
        REQUIRE(central != zz.value().size());
        REQUIRE(central + 28 < zz.value().size());
        auto patched = zz.value();
        putLe32Bytes(patched, central + 24, static_cast<std::uint32_t>(kMaxEntryBytes + 1));
        const std::span<const std::byte> view(patched.data(), patched.size());
        auto bad = readZip(view, std::numeric_limits<std::size_t>::max()); // even an unlimited caller is capped
        REQUIRE_FALSE(bad);
        CHECK(bad.error().message.find("too large") != std::string::npos);
    }
}

TEST_CASE("pr-e1e2 zip: multi-chunk streaming inflate round-trips entries larger than 64 KiB", "[pr-e1e2][zip]")
{
    // 200'000 bytes span several 64 KiB inflate chunks; 70'000 fills the first chunk exactly past its
    // end (the Z_FINISH/Z_BUF_ERROR regression); empty + stored entries cover the other paths.
    const std::vector<ZipEntry> in{{"big.wav", noiseBytes(200000, 11), 1},
                                   {"noise.wav", noiseBytes(70000, 3), 1},
                                   {"empty.wav", {}, 1},
                                   {"tree.prj", bytesOf(std::string(300, 'x')), 0}};
    auto z = writeZip(in);
    REQUIRE(z.ok());
    const std::span<const std::byte> view(z.value().data(), z.value().size());
    auto back = readZip(view, std::size_t{4} << 20);
    INFO((back.ok() ? std::string() : back.error().message + " / " + back.error().detail));
    REQUIRE(back.ok());
    REQUIRE(back.value().size() == in.size());
    for (std::size_t k = 0; k < in.size(); ++k)
    {
        INFO("entry " << k << " " << in[k].name);
        CHECK(back.value()[k].name == in[k].name);
        CHECK(back.value()[k].data == in[k].data);
    }
}
