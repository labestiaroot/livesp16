// Damaged files never crash the header probe or the decoder (ported from v1 tests/unit/library/test_fuzz.cpp): valid
// files from the test encoder, then bytes flipped, 32-bit fields set to extremes, truncated or extended (deterministic
// seeds), plus a cancel in the middle of a decode and the progress it reports.
#include "FlacTestEncoder.h"
#include "LibraryTestAudio.h"

#include "services/library/Decoder.h"
#include "services/library/FlacDecoder.h"

#include <catch_amalgamated.hpp>

#include <cmath>

using namespace services::library;

namespace
{
struct Rng
{
    std::uint32_t x;
    std::uint32_t next()
    {
        x ^= x << 13, x ^= x >> 17, x ^= x << 5;
        return x;
    }
    std::size_t below(std::size_t n) { return n == 0 ? 0 : next() % n; }
};

std::vector<unsigned char> mutate(std::vector<unsigned char> b, Rng& r)
{
    const int kind = static_cast<int>(r.below(5));
    const int edits = 1 + static_cast<int>(r.below(8));
    for (int i = 0; i < edits && ! b.empty(); ++i)
    {
        const std::size_t at = r.below(std::min<std::size_t>(b.size(), kind == 0 ? b.size() : 96)); // headers mostly
        switch (kind)
        {
        case 0:
        case 1:
            b[at] = static_cast<unsigned char>(r.next());
            break;
        case 2: // a 32-bit field set to an extreme
        {
            const std::uint32_t v = r.below(2) ? 0xFFFFFFFFu : static_cast<std::uint32_t>(r.below(3));
            for (int k = 0; k < 4 && at + static_cast<std::size_t>(k) < b.size(); ++k)
                b[at + static_cast<std::size_t>(k)] = static_cast<unsigned char>(v >> (8 * k));
            break;
        }
        case 3:
            b.resize(r.below(b.size()));
            break;
        case 4:
            b.insert(b.begin() + static_cast<std::ptrdiff_t>(at), static_cast<unsigned char>(r.next()));
            break;
        }
    }
    return b;
}

// A source that sets a cancel flag once `after` bytes of audio data have been read.
class CancellingSource final : public ByteSource
{
public:
    CancellingSource(const std::vector<unsigned char>& b, std::atomic<bool>& cancel, std::size_t after)
        : mem_(b.data(), b.size()), cancel_(cancel), after_(after)
    {
    }
    std::int64_t size() const noexcept override { return mem_.size(); }
    std::size_t read(std::int64_t offset, void* dst, std::size_t n) noexcept override
    {
        const std::size_t got = mem_.read(offset, dst, n);
        if (n > 64 && (read_ += got) >= after_)
            cancel_.store(true);
        return got;
    }

private:
    MemorySource mem_;
    std::atomic<bool>& cancel_;
    std::size_t after_, read_ = 0;
};
} // namespace

TEST_CASE("lib.fuzz: 2000 mutated WAV/AIFF/AIFC files never crash the probe or the decoder", "[library][fuzz]")
{
    using libtest::Container;
    std::vector<std::vector<unsigned char>> seeds;
    for (auto c : {Container::Wav, Container::WavExtensible, Container::Aiff, Container::Aifc})
        for (auto e : {PcmEncoding::S16, PcmEncoding::S24, PcmEncoding::F32, PcmEncoding::F64})
        {
            if (e == PcmEncoding::F64 && c == Container::Aiff)
                continue; // plain AIFF has no float
            libtest::Spec s;
            s.container = c, s.encoding = e, s.channels = 1 + static_cast<int>(seeds.size() % 3);
            s.rate = seeds.size() % 2 ? 48000 : 44100;
            s.loopStart = 5, s.loopEnd = 50;
            std::vector<std::vector<float>> src(static_cast<std::size_t>(s.channels), libtest::noise(64, 9));
            seeds.push_back(libtest::encode(s, src));
        }

    Rng rng {12345};
    int decoded = 0, refused = 0;
    constexpr int kCases = 2000;
    for (int i = 0; i < kCases; ++i)
    {
        const auto bytes = mutate(seeds[static_cast<std::size_t>(i) % seeds.size()], rng);
        MemorySource in(bytes.data(), bytes.size());
        (void) probeAudio(in);
        DecodeReport report;
        DecodeOptions options;
        options.limitBytes = 64 << 20; // a mutated size never makes the test allocate gigabytes
        auto r = Decoder::decode(in, i % 2 ? 44100.0 : 48000.0, report, options);
        if (r.ok())
        {
            ++decoded;
            const auto& b = *r.value().buffer;
            REQUIRE((b.channels == 1 || b.channels == 2));
            for (int c = 0; c < b.channels; ++c)
                for (std::int64_t k = 0; k < b.frames; ++k)
                    REQUIRE(std::isfinite(b.sampleAt(c, k)));
            if (r.value().loopStart)
            {
                CHECK(*r.value().loopStart >= 0);
                CHECK(*r.value().loopEnd <= b.frames);
            }
        }
        else
        {
            ++refused;
            CHECK_FALSE(r.error().message.empty());
        }
    }
    INFO("decoded " << decoded << ", refused " << refused);
    CHECK(decoded + refused == kCases);
    CHECK(decoded > 0);
    CHECK(refused > 0);
}

TEST_CASE("lib.fuzz: random bytes and every truncation of a header are refused or decoded, never a crash",
          "[library][fuzz]")
{
    Rng rng {99};
    for (int i = 0; i < 300; ++i)
    {
        std::vector<unsigned char> b(rng.below(200));
        for (auto& x : b)
            x = static_cast<unsigned char>(rng.next());
        if (b.size() >= 12 && i % 2 == 0) // a plausible container tag over random chunks
            std::memcpy(b.data(), i % 4 == 0 ? "RIFF\0\0\0\0WAVE" : "FORM\0\0\0\0AIFC", 12);
        MemorySource in(b.data(), b.size());
        DecodeReport report;
        DecodeOptions options;
        options.limitBytes = 16 << 20;
        (void) Decoder::decode(in, 44100, report, options);
    }
    libtest::Spec s;
    s.container = libtest::Container::Aifc;
    s.loopStart = 1, s.loopEnd = 3;
    const auto good = libtest::encode(s, {libtest::noise(16, 4)});
    for (std::size_t n = 0; n <= good.size(); ++n)
    {
        std::vector<unsigned char> cut(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(n));
        MemorySource in(cut.data(), cut.size());
        DecodeReport report;
        auto r = Decoder::decode(in, 48000, report);
        if (r.ok())
            CHECK(r.value().buffer->frames >= 0);
    }
}

TEST_CASE("lib.decoder: a cancel in the middle of a decode stops it; progress runs 0 to 1", "[library][decoder]")
{
    libtest::Spec s;
    s.encoding = PcmEncoding::S16;
    s.channels = 2;
    const auto bytes = libtest::encode(s, {libtest::noise(400000, 1), libtest::noise(400000, 2)}); // 1.6 MB of PCM
    {
        std::atomic<bool> cancel {false};
        std::atomic<float> progress {0.0f};
        CancellingSource in(bytes, cancel, 600000);
        DecodeOptions o;
        o.cancel = &cancel;
        o.progress = &progress;
        DecodeReport report;
        auto r = Decoder::decode(in, 44100, report, o);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().message == Decoder::kCancelled);
        CHECK(progress.load() > 0.0f);
        CHECK(progress.load() < 1.0f);
    }
    for (double rate : {44100.0, 48000.0})
    {
        std::atomic<float> progress {0.0f};
        MemorySource in(bytes.data(), bytes.size());
        DecodeOptions o;
        o.progress = &progress;
        DecodeReport report;
        REQUIRE(Decoder::decode(in, rate, report, o).ok());
        CHECK(progress.load() == 1.0f);
    }
}

TEST_CASE("lib.fuzz: adversarial corrupt FLAC streams and bitflips never crash or hang", "[library][fuzz][flac]")
{
    std::vector<std::int32_t> ch0(128), ch1(128);
    for (int i = 0; i < 128; ++i)
    {
        ch0[static_cast<std::size_t>(i)] = static_cast<std::int32_t>(10000.0 * std::sin(0.15 * i));
        ch1[static_cast<std::size_t>(i)] = static_cast<std::int32_t>(-8000.0 * std::cos(0.11 * i));
    }
    auto makeValid = [&](flactest::SubframeMode mode, bool ms) {
        flactest::FlacSpec s;
        s.sampleRate = 44100;
        s.channels = 2;
        s.bitsPerSample = 16;
        s.blockSize = 64;
        s.midSide = ms;
        s.mode = mode;
        return flactest::encodeFlac(s, {ch0, ch1});
    };

    const std::vector<std::vector<unsigned char>> seeds = {
        makeValid(flactest::SubframeMode::Verbatim, false),
        makeValid(flactest::SubframeMode::Fixed2, false),
        makeValid(flactest::SubframeMode::Lpc2, true),
    };
    const auto& base = seeds[1];
    // Offset in `base` where first audio frame starts: 4 ("fLaC") + 4 (block hdr) + 34 (STREAMINFO) = 42.
    constexpr std::size_t kFrameStart = 42;

    auto expectRefused = [](const std::vector<unsigned char>& bytes) {
        MemorySource in(bytes.data(), bytes.size());
        (void) probeAudio(in);
        DecodeReport report;
        DecodeOptions opt;
        opt.limitBytes = 16 << 20;
        auto r = Decoder::decode(in, 44100.0, report, opt);
        CHECK_FALSE(r.ok());
        CHECK_FALSE(r.error().message.empty());
    };

    // 1. Corrupted fLaC magic.
    {
        auto bad = base;
        bad[0] = 'x';
        expectRefused(bad);
    }
    // 2. Truncated header at every byte up to kFrameStart.
    for (std::size_t n = 0; n < kFrameStart; ++n)
    {
        std::vector<unsigned char> cut(base.begin(), base.begin() + static_cast<std::ptrdiff_t>(n));
        expectRefused(cut);
    }
    // 3. sampleRate = 0 in STREAMINFO (bytes 18..20 hold upper 20 bits of packed 64-bit at offset 18).
    {
        auto bad = base;
        bad[18] = 0;
        bad[19] = 0;
        bad[20] &= 0x0Fu;
        expectRefused(bad);
    }
    // 4. bitsPerSample = 5 (bps-1 = 4 -> bits 40..36 of packed at offset 18, i.e., low bit of byte 20 & top nibble of 21).
    {
        auto bad = base;
        bad[20] = static_cast<unsigned char>((bad[20] & 0xFEu) | 0u);
        bad[21] = static_cast<unsigned char>((bad[21] & 0x0Fu) | (4u << 4));
        expectRefused(bad);
    }
    // 5. Huge / inconsistent maxBlockSize (minBs=64, maxBs=65535 -> valid STREAMINFO, or maxBs < minBs -> refused).
    {
        auto badBounds = base;
        badBounds[8] = 0x00u;
        badBounds[9] = 0x02u; // minBs = 2 (< 16)
        expectRefused(badBounds);

        auto hugeMax = base;
        hugeMax[10] = 0xFFu;
        hugeMax[11] = 0xFFu; // maxBlockSize = 65535
        MemorySource in(hugeMax.data(), hugeMax.size());
        DecodeReport rep;
        DecodeOptions opt;
        opt.limitBytes = 16 << 20;
        auto r = Decoder::decode(in, 44100.0, rep, opt);
        REQUIRE(r.ok()); // valid stream with large maxBlockSize bounded safely

        // Frame declaring invalid chAssign = 12 (> 10 / 9+ channels).
        auto badChAssign = base;
        badChAssign[kFrameStart + 3] = static_cast<unsigned char>((12u << 4) | (badChAssign[kFrameStart + 3] & 0x0Fu));
        expectRefused(badChAssign);
    }
    // 6. Invalid CRC-8 header (corrupt frame header byte before CRC-8) and invalid CRC-16 footer (last byte).
    {
        auto badCrc8 = base;
        badCrc8[kFrameStart + 2] ^= 0x01u;
        expectRefused(badCrc8);

        auto badCrc16 = base;
        badCrc16.back() ^= 0xFFu;
        expectRefused(badCrc16);
    }
    // 7. Runaway Rice unary zeros inside Fixed subframe residual.
    {
        std::vector<unsigned char> runaway(base.begin(), base.begin() + static_cast<std::ptrdiff_t>(kFrameStart));
        // Valid 64-frame mono 16-bit header at 44.1 kHz, Fixed1 subframe, residual method=0, partOrder=0, rice=0,
        // followed by 512 bytes of 0x00 (4096 runaway unary zero bits!).
        std::vector<unsigned char> hdr {0xFFu, 0xF8u, 0x79u, 0x08u, 0x00u, 0x00u, 0x3Fu}; // bs=64(7->16bit), sr=44100(9), ch=1(0), ss=16(4), frame=0, bs-1=63
        // Compute exact CRC-8 for hdr:
        std::uint8_t c8 = 0;
        for (unsigned char b : hdr)
        {
            c8 ^= b;
            for (int bit = 0; bit < 8; ++bit)
                c8 = (c8 & 0x80u) ? static_cast<std::uint8_t>((c8 << 1) ^ 0x07u) : static_cast<std::uint8_t>(c8 << 1);
        }
        hdr.push_back(c8);
        // Set STREAMINFO channels = 1 (byte 20 bits 3..1 = 0).
        runaway[20] &= static_cast<unsigned char>(~0x0Eu);
        runaway.insert(runaway.end(), hdr.begin(), hdr.end());
        runaway.push_back(static_cast<unsigned char>((8 + 1) << 1)); // Fixed1 subframe
        runaway.push_back(0x00u);
        runaway.push_back(0x00u); // warm-up sample (16 bits)
        runaway.push_back(0x00u); // codingMethod=0 (2b), partOrder=0 (4b), high 2b of riceParam=0
        runaway.insert(runaway.end(), 512, 0x00u); // 4096 consecutive zero bits
        expectRefused(runaway);
    }
    // 8. 600 deterministic bitflips / truncations / insertions across VERBATIM, FIXED, LPC, and mid-side seeds.
    Rng rng {424242};
    int okCount = 0, failCount = 0;
    for (int i = 0; i < 600; ++i)
    {
        auto bytes = mutate(seeds[static_cast<std::size_t>(i) % seeds.size()], rng);
        MemorySource in(bytes.data(), bytes.size());
        (void) probeAudio(in);
        DecodeReport report;
        DecodeOptions opt;
        opt.limitBytes = 16 << 20;
        auto r = Decoder::decode(in, 44100.0, report, opt);
        if (r.ok())
        {
            ++okCount;
            const auto& b = *r.value().buffer;
            REQUIRE((b.channels == 1 || b.channels == 2));
            for (int c = 0; c < b.channels; ++c)
                for (std::int64_t k = 0; k < b.frames; ++k)
                    REQUIRE(std::isfinite(b.sampleAt(c, k)));
        }
        else
        {
            ++failCount;
            CHECK_FALSE(r.error().message.empty());
        }
    }
    CHECK(okCount + failCount == 600);
    CHECK(failCount > 0);
}
