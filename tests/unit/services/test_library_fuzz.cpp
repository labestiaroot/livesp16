// Damaged files never crash the header probe or the decoder (ported from v1 tests/unit/library/test_fuzz.cpp): valid
// files from the test encoder, then bytes flipped, 32-bit fields set to extremes, truncated or extended (deterministic
// seeds), plus a cancel in the middle of a decode and the progress it reports.
#include "LibraryTestAudio.h"

#include "services/library/Decoder.h"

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
