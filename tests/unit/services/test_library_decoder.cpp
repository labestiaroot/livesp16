// Decoder, formats, resampler and hash (LIB-020/021/022; ported from v1 tests/unit/library/test_decoder.cpp): every
// format/bit depth decodes within 1 LSB of the source, > 2 channels mix down with a note, a 48 kHz file resamples with
// ≤ −90 dB aliasing in 0–18 kHz, buffers are padded and 16-byte aligned, damaged files are refused with a message.
#include "FlacTestEncoder.h"
#include "LibraryTestAudio.h"

#include "base/threads/ThreadMap.h"
#include "services/library/Decoder.h"
#include "services/library/DiskStreamer.h"
#include "services/library/Hash.h"
#include "services/library/Resampler.h"
#include "services/library/WavFileWriter.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstring>
#include <thread>

using namespace services::library;
using libtest::Container;
using libtest::Spec;

namespace
{
base::Result<DecodedAudio> decodeBytes(const std::vector<unsigned char>& bytes, double rate, DecodeReport& report,
                                       const DecodeOptions& options = {})
{
    MemorySource in(bytes.data(), bytes.size());
    return Decoder::decode(in, rate, report, options);
}

const char* name(Container c)
{
    switch (c)
    {
    case Container::Wav:
        return "WAV";
    case Container::WavExtensible:
        return "WAV-EXT";
    case Container::Aiff:
        return "AIFF";
    case Container::Aifc:
        return "AIFC";
    }
    return "?";
}

// Largest |out − quantised(src)| in LSBs of the encoding.
double maxErrorLsb(const dsp::SampleBuffer& b, const std::vector<std::vector<float>>& src, PcmEncoding e)
{
    const double lsb = e == PcmEncoding::F32 || e == PcmEncoding::F64 ? 1.0 / 8388608.0 : 1.0 / libtest::sampleMax(e);
    double worst = 0;
    for (std::size_t c = 0; c < src.size(); ++c)
        for (std::size_t i = 0; i < src[c].size(); ++i)
            worst = std::max(worst, std::fabs(static_cast<double>(b.sampleAt(c, static_cast<std::int64_t>(i))) -
                                              libtest::quantised(static_cast<double>(src[c][i]), e)) /
                                        lsb);
    return worst;
}

// Residual of `x` after removing the best-fitting sine at `hz` (least squares on sin/cos + DC), as dB re the sine.
double residualDb(const float* x, std::int64_t from, std::int64_t to, double hz, double rate)
{
    double ss = 0, sc = 0, cc = 0, xs = 0, xc = 0;
    for (std::int64_t i = from; i < to; ++i)
    {
        const double w = 2 * 3.14159265358979323846 * hz * static_cast<double>(i) / rate;
        const double s = std::sin(w), c = std::cos(w);
        const auto v = static_cast<double>(x[i]);
        ss += s * s, sc += s * c, cc += c * c, xs += v * s, xc += v * c;
    }
    const double det = ss * cc - sc * sc;
    const double a = (xs * cc - xc * sc) / det, b = (xc * ss - xs * sc) / det;
    double sig = 0, res = 0;
    for (std::int64_t i = from; i < to; ++i)
    {
        const double w = 2 * 3.14159265358979323846 * hz * static_cast<double>(i) / rate;
        const double fit = a * std::sin(w) + b * std::cos(w);
        sig += fit * fit;
        res += (static_cast<double>(x[i]) - fit) * (static_cast<double>(x[i]) - fit);
    }
    return 10 * std::log10(res / sig);
}
} // namespace

TEST_CASE("lib.hash: XXH64 matches the reference vectors and streams in any split", "[library][hash]")
{
    CHECK(Xxh64::of("", 0) == 0xEF46DB3751D8E999ULL);
    CHECK(Xxh64::of("abc", 3) == 0x44BC2CF5AD770999ULL);
    const char* spam = "Nobody inspects the spammish repetition";
    CHECK(Xxh64::of(spam, std::strlen(spam)) == 0xFBCEA83C8A378BF1ULL);

    const auto data = libtest::noise(1000, 7);
    const auto* bytes = reinterpret_cast<const unsigned char*>(data.data());
    for (std::size_t len : {0u, 1u, 7u, 31u, 32u, 33u, 63u, 64u, 100u, 1000u, 4000u})
    {
        const std::uint64_t whole = Xxh64::of(bytes, len, 99);
        for (std::size_t split : {1u, 3u, 17u, 32u, 61u})
        {
            Xxh64 h(99);
            for (std::size_t at = 0; at < len; at += split)
                h.update(bytes + at, std::min(split, len - at));
            CHECK(h.digest() == whole);
        }
    }
}

TEST_CASE("lib.decoder: every format and bit depth decodes within 1 LSB of the source", "[library][decoder]")
{
    struct Case
    {
        Container c;
        PcmEncoding e;
        bool sowt;
    };
    const Case cases[] = {
        {Container::Wav, PcmEncoding::U8, false},
        {Container::Wav, PcmEncoding::S16, false},
        {Container::Wav, PcmEncoding::S24, false},
        {Container::Wav, PcmEncoding::S32, false},
        {Container::Wav, PcmEncoding::F32, false},
        {Container::Wav, PcmEncoding::F64, false},
        {Container::WavExtensible, PcmEncoding::S24, false},
        {Container::WavExtensible, PcmEncoding::F32, false},
        {Container::Aiff, PcmEncoding::S8, false},
        {Container::Aiff, PcmEncoding::S16, false},
        {Container::Aiff, PcmEncoding::S24, false},
        {Container::Aiff, PcmEncoding::S32, false},
        {Container::Aifc, PcmEncoding::S16, false},
        {Container::Aifc, PcmEncoding::S16, true},
        {Container::Aifc, PcmEncoding::F32, false},
        {Container::Aifc, PcmEncoding::F64, false},
    };
    for (const auto& k : cases)
        for (int channels : {1, 2})
        {
            INFO(name(k.c) << " encoding " << static_cast<int>(k.e) << " sowt " << k.sowt << " ch " << channels);
            Spec s;
            s.container = k.c, s.encoding = k.e, s.littleEndianAifc = k.sowt, s.channels = channels, s.rate = 44100;
            std::vector<std::vector<float>> src{libtest::noise(1001, 1)};
            if (channels == 2)
                src.push_back(libtest::sine(1001, 440, 44100, 0.99));
            src[0][0] = 1.0f, src[0][1] = -1.0f; // full scale both ways (clipped to max − 1 LSB by the encoder)
            DecodeReport report;
            auto r = decodeBytes(libtest::encode(s, src), 44100, report);
            REQUIRE(r.ok());
            const auto& b = *r.value().buffer;
            CHECK(b.frames == 1001);
            CHECK(b.channels == channels);
            CHECK(b.sampleRate == 44100);
            CHECK_FALSE(report.resampled);
            CHECK(maxErrorLsb(b, src, k.e) <= 1.0);
        }
}

TEST_CASE("lib.decoder: buffers are padded with zeros and 16-byte aligned; mono reads ch[1] = ch[0]",
          "[library][decoder]")
{
    for (int channels : {1, 2})
        for (std::int64_t frames : {0, 1, 5, 64, 1027})
        {
            Spec s;
            s.channels = channels;
            std::vector<std::vector<float>> src(static_cast<std::size_t>(channels),
                                                std::vector<float>(static_cast<std::size_t>(frames), 0.5f));
            DecodeReport report;
            auto r = decodeBytes(libtest::encode(s, src), 44100, report);
            REQUIRE(r.ok());
            const auto& b = *r.value().buffer;
            REQUIRE(b.frames == frames);
            CHECK(b.isInt16());
            if (b.isInt16())
            {
                for (int c = 0; c < 2; ++c)
                {
                    CHECK(b.ch[c] == nullptr);
                    CHECK(reinterpret_cast<std::uintptr_t>(b.ch16[c]) % 16 == 0);
                    for (int i = 1; i <= dsp::SampleBuffer::pad; ++i)
                    {
                        CHECK(b.ch16[c][-i] == 0);
                        CHECK(b.ch16[c][frames + i - 1] == 0);
                    }
                }
                if (channels == 1)
                    CHECK(b.ch16[1] == b.ch16[0]);
            }
            else
            {
                for (int c = 0; c < 2; ++c)
                {
                    CHECK(reinterpret_cast<std::uintptr_t>(b.ch[c]) % 16 == 0);
                    for (int i = 1; i <= dsp::SampleBuffer::pad; ++i)
                    {
                        CHECK(b.ch[c][-i] == 0.0f);
                        CHECK(b.ch[c][frames + i - 1] == 0.0f);
                    }
                }
                if (channels == 1)
                    CHECK(b.ch[1] == b.ch[0]);
            }
            CHECK(b.refs.load() == 0);
        }
}

TEST_CASE("lib.decoder: more than two channels mix down to stereo with a note", "[library][decoder]")
{
    Spec s;
    s.channels = 6;
    s.encoding = PcmEncoding::F32;
    std::vector<std::vector<float>> src;
    for (int c = 0; c < 6; ++c)
        src.push_back(std::vector<float>(100, 0.1f * static_cast<float>(c + 1)));
    DecodeReport report;
    auto r = decodeBytes(libtest::encode(s, src), 44100, report);
    REQUIRE(r.ok());
    const auto& b = *r.value().buffer;
    CHECK(b.channels == 2);
    CHECK(report.mixedDown);
    REQUIRE_FALSE(report.notes.empty());
    CHECK(report.notes[0].find("mixed down") != std::string::npos);
    CHECK(std::fabs(b.ch[0][50] - (0.1f + 0.3f + 0.5f) / 3) < 1e-6f); // channels 1, 3, 5 (even indices)
    CHECK(std::fabs(b.ch[1][50] - (0.2f + 0.4f + 0.6f) / 3) < 1e-6f);
}

TEST_CASE("lib.resampler: 48 kHz → 44.1 kHz with <= -90 dB aliasing in 0-18 kHz", "[library][resampler]")
{
    const double tones[] = {997, 5003, 11025, 15013, 17989};
    for (double hz : tones)
    {
        INFO("tone " << hz << " Hz");
        Spec s;
        s.encoding = PcmEncoding::F32;
        s.rate = 48000;
        std::vector<std::vector<float>> src{libtest::sine(48000, hz, 48000, 0.9)};
        DecodeReport report;
        auto r = decodeBytes(libtest::encode(s, src), 44100, report);
        REQUIRE(r.ok());
        const auto& b = *r.value().buffer;
        CHECK(report.resampled);
        CHECK(b.frames == 44100);
        CHECK(b.sampleRate == 44100);
        const double db = residualDb(b.ch[0], 2000, b.frames - 2000, hz, 44100);
        INFO("residual " << db << " dB");
        CHECK(db <= -90.0);
    }
}

TEST_CASE("lib.resampler: the SIMD kernel matches the scalar reference bit for bit; any rate pair keeps length and level",
          "[library][resampler]")
{
    const auto in = libtest::noise(9000, 3, 0.5);
    const std::pair<double, double> pairs[] = {{48000, 44100}, {44100, 48000},   {22050, 44100}, {96000, 44100},
                                               {32000, 48000}, {44100.5, 44100}, {11025, 48000}};
    for (auto [from, to] : pairs)
    {
        INFO(from << " -> " << to);
        const Resampler rs(from, to);
        const std::int64_t n = rs.outputFrames(9000);
        CHECK(std::llabs(n - static_cast<std::int64_t>(std::ceil(9000 * to / from))) <= 1);
        std::vector<float> a(static_cast<std::size_t>(n)), b(static_cast<std::size_t>(n));
        rs.process(in.data(), 9000, a.data(), n, Resampler::Kernel::Scalar);
        rs.process(in.data(), 9000, b.data(), n, Resampler::Kernel::Simd);
        CHECK(a == b);
        // DC passes at unity gain (every phase normalised).
        std::vector<float> dc(4000, 0.25f), out(static_cast<std::size_t>(rs.outputFrames(4000)));
        rs.process(dc.data(), 4000, out.data(), static_cast<std::int64_t>(out.size()));
        CHECK(std::fabs(out[out.size() / 2] - 0.25f) < 1e-6f);
    }
}

TEST_CASE("lib.decoder: contentId follows the PCM data, not the file around it", "[library][decoder][hash]")
{
    Spec s;
    s.channels = 2;
    std::vector<std::vector<float>> src{libtest::noise(500, 1), libtest::noise(500, 2)};
    auto bytes = libtest::encode(s, src);
    DecodeReport r1, r2, r3, r4;
    auto a = decodeBytes(bytes, 44100, r1);
    Spec looped = s;
    looped.loopStart = 10, looped.loopEnd = 400; // an extra smpl chunk: same PCM
    auto b = decodeBytes(libtest::encode(looped, src), 44100, r2);
    src[1][250] += 0.01f;
    auto c = decodeBytes(libtest::encode(s, src), 44100, r3);
    auto d = decodeBytes(bytes, 48000, r4); // the same file for another engine rate is another buffer
    REQUIRE((a.ok() && b.ok() && c.ok() && d.ok()));
    CHECK(a.value().buffer->contentId == b.value().buffer->contentId);
    CHECK(a.value().buffer->contentId != c.value().buffer->contentId);
    CHECK(a.value().buffer->contentId != d.value().buffer->contentId);
    CHECK(b.value().loopStart == 10);
    CHECK(b.value().loopEnd == 400);
}

TEST_CASE("lib.decoder: AIFF sustain loops, truncated data, partial and cancelled decodes", "[library][decoder]")
{
    Spec s;
    s.container = Container::Aiff;
    s.loopStart = 100, s.loopEnd = 900;
    std::vector<std::vector<float>> src{libtest::sine(1000, 100, 44100)};
    auto bytes = libtest::encode(s, src);
    {
        DecodeReport report;
        auto r = decodeBytes(bytes, 44100, report);
        REQUIRE(r.ok());
        CHECK(r.value().loopStart == 100);
        CHECK(r.value().loopEnd == 900);
    }
    {
        auto cut = bytes;
        cut.resize(cut.size() - 500); // 250 frames missing
        DecodeReport report;
        auto r = decodeBytes(cut, 44100, report);
        REQUIRE(r.ok());
        CHECK(report.truncated);
        CHECK(r.value().buffer->frames == 750);
        CHECK_FALSE(report.notes.empty());
    }
    {
        DecodeOptions o;
        o.maxSeconds = 0.01; // 441 frames
        DecodeReport report;
        auto r = decodeBytes(bytes, 44100, report, o);
        REQUIRE(r.ok());
        CHECK(report.partial);
        CHECK(r.value().buffer->frames == 441);
    }
    {
        std::atomic<bool> cancel{true};
        DecodeOptions o;
        o.cancel = &cancel;
        DecodeReport report;
        auto r = decodeBytes(bytes, 44100, report, o);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().message == "Cancelled");
    }
}

TEST_CASE("lib.decoder: damaged and unsupported files are refused with a message", "[library][decoder]")
{
    Spec s;
    std::vector<std::vector<float>> src{libtest::sine(100, 100, 44100)};
    const auto good = libtest::encode(s, src);
    // (.at(): GCC 13 -O3 cannot see that `good` is non-empty and warns of a null data() under [])
    auto adpcm = good;
    adpcm.at(20) = 2; // format tag 2 = MS ADPCM
    auto noFmt = good;
    for (int i = 0; i < 4; ++i)
        noFmt.at(static_cast<std::size_t>(12 + i)) = static_cast<unsigned char>("junk"[i]);
    std::vector<unsigned char> text = {'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd', '!', '!'};
    auto zeroChannels = good;
    zeroChannels.at(22) = 0;
    auto badRate = good;
    for (std::size_t i = 24; i < 28; ++i)
        badRate.at(i) = 0;
    for (const std::vector<unsigned char>* bytes : {&adpcm, &noFmt, &text, &zeroChannels, &badRate})
    {
        DecodeReport report;
        auto r = decodeBytes(*bytes, 44100, report);
        REQUIRE_FALSE(r.ok());
        CHECK_FALSE(r.error().message.empty());
    }
    DecodeReport report;
    CHECK(decodeBytes(adpcm, 44100, report).error().message.find("Unsupported") != std::string::npos);
    CHECK(Decoder::decode(std::filesystem::path("/nonexistent/x.wav"), 44100, report).error().message ==
          "File not found");
}

TEST_CASE("lib.decoder: over the memory limit is refused; above 10 minutes loads with a warning", "[library][decoder]")
{
    Spec s;
    s.encoding = PcmEncoding::U8;
    s.rate = 8000;
    std::vector<std::vector<float>> src{std::vector<float>(8000 * 601, 0.25f)}; // 10 min 1 s
    const auto bytes = libtest::encode(s, src);
    {
        DecodeOptions o;
        o.limitBytes = 1 << 20;
        DecodeReport report;
        auto r = decodeBytes(bytes, 8000, report, o);
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().message.find("memory") != std::string::npos);
    }
    DecodeReport report;
    auto r = decodeBytes(bytes, 8000, report);
    REQUIRE(r.ok());
    CHECK(report.longSample);
    CHECK(r.value().buffer->frames == 8000 * 601);
    CHECK(std::any_of(report.notes.begin(), report.notes.end(),
                      [](const std::string& n) { return n.find("Long sample") != std::string::npos; }));
}

TEST_CASE("lib.decoder: the header probe reads length, channels and rate without the data", "[library][decoder]")
{
    Spec s;
    s.channels = 2;
    s.rate = 48000;
    s.encoding = PcmEncoding::S24;
    std::vector<std::vector<float>> src{libtest::noise(4800, 1), libtest::noise(4800, 2)};
    libtest::TempDir tmp;
    const auto file = tmp / "a.wav";
    REQUIRE(libtest::writeFile(file, libtest::encode(s, src)));
    auto info = probeAudioFile(file);
    REQUIRE(info.ok());
    CHECK(info.value().frames == 4800);
    CHECK(info.value().channels == 2);
    CHECK(info.value().sampleRate == 48000);
    CHECK(info.value().bitsPerSample == 24);
    CHECK(info.value().seconds() == 0.1);
    CHECK(isAudioFileName("Kick.WAV"));
    CHECK(isAudioFileName("x.aif"));
    CHECK(isAudioFileName("x.aiff"));
    CHECK_FALSE(isAudioFileName(".hidden.wav"));
    CHECK_FALSE(isAudioFileName("notes.txt"));
    CHECK_FALSE(isAudioFileName("kick.wav.json"));
}

TEST_CASE("lib.decoder: FileSource::AccessHint::Sequential matches Default bit-for-bit and releaseCache runs cleanly",
          "[library][decoder]")
{
    Spec s;
    s.container = Container::Wav;
    s.encoding = PcmEncoding::S16;
    s.channels = 2;
    s.rate = 44100;
    // 4096 stereo S16 frames (~16 KiB) exceeds FileSource::kHeadBytes (4096) so both head and pread paths run.
    std::vector<std::vector<float>> src {libtest::noise(4096, 17), libtest::sine(4096, 440, 44100, 0.85)};
    const auto wavBytes = libtest::encode(s, src);
    REQUIRE(wavBytes.size() > FileSource::kHeadBytes);

    libtest::TempDir tmp("seq");
    const auto file = tmp / "sequential_parity.wav";
    REQUIRE(libtest::writeFile(file, wavBytes));

    auto defSrc = FileSource::open(file);
    auto seqSrc = FileSource::open(file, FileSource::AccessHint::Sequential);
    REQUIRE(defSrc.ok());
    REQUIRE(seqSrc.ok());
    REQUIRE(defSrc.value()->size() == static_cast<std::int64_t>(wavBytes.size()));
    REQUIRE(seqSrc.value()->size() == defSrc.value()->size());

    // Raw ByteSource::read() parity across head and tail offsets.
    std::vector<unsigned char> rawDef(wavBytes.size()), rawSeq(wavBytes.size());
    constexpr std::size_t kChunk = 1500;
    for (std::size_t off = 0; off < wavBytes.size(); off += kChunk)
    {
        const std::size_t want = std::min(kChunk, wavBytes.size() - off);
        REQUIRE(defSrc.value()->read(static_cast<std::int64_t>(off), rawDef.data() + off, want) == want);
        REQUIRE(seqSrc.value()->read(static_cast<std::int64_t>(off), rawSeq.data() + off, want) == want);
    }
    CHECK(rawDef == wavBytes);
    CHECK(rawSeq == rawDef);

    // Full Decoder::decode() bit-for-bit parity.
    DecodeReport repDef, repSeq;
    auto decDef = Decoder::decode(*defSrc.value(), 44100, repDef);
    auto decSeq = Decoder::decode(*seqSrc.value(), 44100, repSeq);
    REQUIRE(decDef.ok());
    REQUIRE(decSeq.ok());
    const auto& bufDef = *decDef.value().buffer;
    const auto& bufSeq = *decSeq.value().buffer;
    REQUIRE(bufSeq.frames == bufDef.frames);
    REQUIRE(bufSeq.channels == bufDef.channels);
    REQUIRE(bufSeq.sampleRate == bufDef.sampleRate);
    CHECK(bufSeq.contentId == bufDef.contentId);
    REQUIRE(bufSeq.storage == bufDef.storage);
    for (int c = 0; c < bufDef.channels; ++c)
    {
        if (bufDef.isInt16())
            CHECK(std::memcmp(bufSeq.ch16[c], bufDef.ch16[c],
                              static_cast<std::size_t>(bufDef.frames) * sizeof(std::int16_t)) == 0);
        else
            CHECK(std::memcmp(bufSeq.ch[c], bufDef.ch[c],
                              static_cast<std::size_t>(bufDef.frames) * sizeof(float)) == 0);
    }

    // releaseCache() executes cleanly and leaves the FileSource usable.
    seqSrc.value()->releaseCache();
    defSrc.value()->releaseCache();
    unsigned char hdr[12] {};
    REQUIRE(seqSrc.value()->read(0, hdr, sizeof(hdr)) == sizeof(hdr));
    CHECK(std::memcmp(hdr, "RIFF", 4) == 0);
}

TEST_CASE("lib.decoder: native 1-2ch U8/S8/S16 use Int16 storage; 24/32-bit, resampled, and mixdowns use Float32",
          "[library][decoder]")
{
    struct Case
    {
        Container c;
        PcmEncoding e;
        int channels;
        double rate;
        bool expectInt16;
    };
    const Case cases[] = {
        {Container::Wav, PcmEncoding::U8, 1, 44100.0, true},
        {Container::Wav, PcmEncoding::U8, 2, 44100.0, true},
        {Container::Aiff, PcmEncoding::S8, 1, 44100.0, true},
        {Container::Aiff, PcmEncoding::S8, 2, 44100.0, true},
        {Container::Wav, PcmEncoding::S16, 1, 44100.0, true},
        {Container::Wav, PcmEncoding::S16, 2, 44100.0, true},
        {Container::Wav, PcmEncoding::S24, 1, 44100.0, false},
        {Container::Wav, PcmEncoding::S24, 2, 44100.0, false},
        {Container::Wav, PcmEncoding::F32, 1, 44100.0, false},
        {Container::Wav, PcmEncoding::F32, 2, 44100.0, false},
        {Container::Wav, PcmEncoding::S16, 1, 48000.0, false},
        {Container::Wav, PcmEncoding::S16, 2, 48000.0, false},
        {Container::Wav, PcmEncoding::S16, 4, 44100.0, false},
    };
    for (const auto& k : cases)
    {
        INFO(name(k.c) << " enc=" << static_cast<int>(k.e) << " ch=" << k.channels << " rate=" << k.rate);
        Spec s;
        s.container = k.c;
        s.encoding = k.e;
        s.channels = k.channels;
        s.rate = k.rate;
        std::vector<std::vector<float>> src;
        for (int c = 0; c < k.channels; ++c)
            src.push_back(libtest::sine(256, 220.0 * (c + 1), k.rate, 0.75));
        DecodeReport report;
        auto r = decodeBytes(libtest::encode(s, src), 44100.0, report);
        REQUIRE(r.ok());
        const auto& b = *r.value().buffer;
        CHECK(b.isInt16() == k.expectInt16);
        if (k.expectInt16)
        {
            CHECK(b.ch[0] == nullptr);
            CHECK(b.ch[1] == nullptr);
            CHECK(b.ch16[0] != nullptr);
            CHECK(b.ch16[1] != nullptr);
        }
        else
        {
            CHECK(b.ch[0] != nullptr);
            CHECK(b.ch[1] != nullptr);
            CHECK(b.ch16[0] == nullptr);
            CHECK(b.ch16[1] == nullptr);
        }
    }
}

TEST_CASE("lib.streamer: shouldStream rules and end-to-end DiskStreamer sequential read, seek, and close",
          "[library][streamer]")
{
    AudioFileInfo info;
    info.container = AudioContainer::Wav;
    info.encoding = PcmEncoding::S16;
    info.channels = 2;
    info.sampleRate = 44100.0;
    info.frames = DiskStreamer::kDefaultThresholdFrames;

    CHECK(DiskStreamer::shouldStream(info, 44100.0));
    {
        auto u8 = info;
        u8.encoding = PcmEncoding::U8;
        CHECK(DiskStreamer::shouldStream(u8, 44100.0));
        auto s8 = info;
        s8.encoding = PcmEncoding::S8;
        u8.channels = 1;
        CHECK(DiskStreamer::shouldStream(u8, 44100.0));
        CHECK(DiskStreamer::shouldStream(s8, 44100.0));
    }
    {
        auto shortFile = info;
        shortFile.frames = DiskStreamer::kDefaultThresholdFrames - 1;
        CHECK_FALSE(DiskStreamer::shouldStream(shortFile, 44100.0));
        auto zeroFile = info;
        zeroFile.frames = 0;
        CHECK_FALSE(DiskStreamer::shouldStream(zeroFile, 44100.0));
        auto badCh0 = info;
        badCh0.channels = 0;
        CHECK_FALSE(DiskStreamer::shouldStream(badCh0, 44100.0));
        auto badCh3 = info;
        badCh3.channels = 3;
        CHECK_FALSE(DiskStreamer::shouldStream(badCh3, 44100.0));
        for (PcmEncoding enc : {PcmEncoding::S24, PcmEncoding::S32, PcmEncoding::F32, PcmEncoding::F64})
        {
            auto unsupported = info;
            unsupported.encoding = enc;
            CHECK_FALSE(DiskStreamer::shouldStream(unsupported, 44100.0));
        }
        auto resampled = info;
        resampled.sampleRate = 48000.0;
        CHECK_FALSE(DiskStreamer::shouldStream(resampled, 44100.0));
    }

    // End-to-end DiskStreamer test over a multi-second 16-bit stereo WAV file.
    constexpr std::int64_t kFrames = 132300; // 3.0 s at 44.1 kHz
    constexpr int kPreRoll = 4096;
    constexpr std::size_t kRingFrames = 8192;
    Spec s;
    s.container = Container::Wav;
    s.encoding = PcmEncoding::S16;
    s.channels = 2;
    s.rate = 44100.0;
    std::vector<std::vector<float>> src {
        libtest::sine(kFrames, 330.0, 44100.0, 0.85),
        libtest::sine(kFrames, 550.0, 44100.0, 0.65),
    };
    const auto wavBytes = libtest::encode(s, src);
    libtest::TempDir tmp("streamer");
    const auto wavFile = tmp / "stream_3s.wav";
    REQUIRE(libtest::writeFile(wavFile, wavBytes));

    // Reference decoded PCM buffer.
    DecodeReport refReport;
    auto refSrc = FileSource::open(wavFile);
    REQUIRE(refSrc.ok());
    auto refDec = Decoder::decode(*refSrc.value(), 44100.0, refReport);
    REQUIRE(refDec.ok());
    const auto& refBuf = *refDec.value().buffer;
    REQUIRE(refBuf.frames == kFrames);
    REQUIRE(refBuf.isInt16());

    DiskStreamer streamer(base::threads::ThreadMap {});
    auto openRes = streamer.openStream(wavFile, 44100.0, kPreRoll, kRingFrames);
    REQUIRE(openRes.ok());
    auto session = openRes.value();
    REQUIRE(session->ring.totalFrames() == kFrames);
    REQUIRE(session->ring.preRollFrames() == kPreRoll);
    REQUIRE(session->ring.ringCapacity() == kRingFrames);

    auto waitAvailable = [&](std::size_t need) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (session->ring.availableToRead() < need)
        {
            streamer.notify();
            if (std::chrono::steady_clock::now() >= deadline)
                return false;
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        return true;
    };

    // Sequential read past preRollFrames through EOF with 0 underruns and bit-exact float match.
    constexpr int kBlock = 512;
    std::vector<float> outL(kBlock), outR(kBlock);
    std::int64_t pos = 0;
    int mismatches = 0;
    while (pos < kFrames)
    {
        const int want = static_cast<int>(std::min<std::int64_t>(kBlock, kFrames - pos));
        if (pos >= kPreRoll)
        {
            const std::size_t needRing = static_cast<std::size_t>(
                std::min<std::int64_t>(want, kFrames - std::max<std::int64_t>(pos, kPreRoll)));
            REQUIRE(waitAvailable(needRing));
        }
        const int got = session->ring.readFrames(pos, outL.data(), outR.data(), want);
        REQUIRE(got == want);
        for (int i = 0; i < got; ++i)
        {
            if (std::bit_cast<std::uint32_t>(outL[static_cast<std::size_t>(i)]) !=
                    std::bit_cast<std::uint32_t>(refBuf.sampleAt(0, pos + i)) ||
                std::bit_cast<std::uint32_t>(outR[static_cast<std::size_t>(i)]) !=
                    std::bit_cast<std::uint32_t>(refBuf.sampleAt(1, pos + i)))
                ++mismatches;
        }
        pos += got;
        streamer.notify();
    }
    CHECK(mismatches == 0);
    CHECK(session->ring.underruns() == 0);

    // Seek forward/back into ring region and verify refill & bit-exact parity.
    constexpr std::int64_t kSeekRing = 80000;
    session->ring.requestSeek(kSeekRing);
    const auto seekDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (session->ring.ringBaseFrame() != kSeekRing || session->ring.availableToRead() < 1024)
    {
        streamer.notify();
        REQUIRE(std::chrono::steady_clock::now() < seekDeadline);
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    std::vector<float> seekL(1024), seekR(1024);
    REQUIRE(session->ring.readFrames(kSeekRing, seekL.data(), seekR.data(), 1024) == 1024);
    int seekMismatches = 0;
    for (int i = 0; i < 1024; ++i)
    {
        if (std::bit_cast<std::uint32_t>(seekL[static_cast<std::size_t>(i)]) !=
                std::bit_cast<std::uint32_t>(refBuf.sampleAt(0, kSeekRing + i)) ||
            std::bit_cast<std::uint32_t>(seekR[static_cast<std::size_t>(i)]) !=
                std::bit_cast<std::uint32_t>(refBuf.sampleAt(1, kSeekRing + i)))
            ++seekMismatches;
    }
    CHECK(seekMismatches == 0);
    CHECK(session->ring.underruns() == 0);

    // Seek back into pre-roll region: immediately readable without waiting on ring.
    session->ring.requestSeek(500);
    streamer.notify();
    REQUIRE(session->ring.readFrames(500, seekL.data(), seekR.data(), 256) == 256);
    for (int i = 0; i < 256; ++i)
    {
        CHECK(std::bit_cast<std::uint32_t>(seekL[static_cast<std::size_t>(i)]) ==
              std::bit_cast<std::uint32_t>(refBuf.sampleAt(0, 500 + i)));
        CHECK(std::bit_cast<std::uint32_t>(seekR[static_cast<std::size_t>(i)]) ==
              std::bit_cast<std::uint32_t>(refBuf.sampleAt(1, 500 + i)));
    }

    streamer.closeStream(session);
    CHECK(session->closed.load());
}

TEST_CASE("lib.decoder: clean-room RFC-9639 FLAC decodes 16-bit/44.1kHz bit-exact to Int16 and 24-bit/48kHz to Float32",
          "[library][decoder][flac]")
{
    CHECK(isAudioFileName("break.flac"));
    CHECK(isAudioFileName("BREAK.FLAC"));

    constexpr int kFrames = 600;
    auto gen16 = [](int c, int i) -> std::int32_t {
        const double w = 2.0 * 3.14159265358979323846 * (c == 0 ? 440.0 : 660.0) * static_cast<double>(i) / 44100.0;
        return static_cast<std::int32_t>(std::lround(24000.0 * std::sin(w) + ((i * 7 + c * 13) % 17 - 8)));
    };
    std::vector<std::int32_t> mono16(kFrames), stereoL16(kFrames), stereoR16(kFrames);
    for (int i = 0; i < kFrames; ++i)
    {
        mono16[static_cast<std::size_t>(i)] = gen16(0, i);
        stereoL16[static_cast<std::size_t>(i)] = gen16(0, i);
        stereoR16[static_cast<std::size_t>(i)] = gen16(1, i);
    }

    // 16-bit 44.1 kHz mono & stereo across VERBATIM, FIXED1..4, LPC2, and mid-side -> SampleStorage::Int16 bit-exact.
    struct Flac16Case
    {
        int channels;
        bool midSide;
        flactest::SubframeMode mode;
        bool zeroTotal;
    };
    const Flac16Case cases16[] = {
        {1, false, flactest::SubframeMode::Verbatim, false},
        {1, false, flactest::SubframeMode::Fixed1, false},
        {1, false, flactest::SubframeMode::Fixed3, false},
        {1, false, flactest::SubframeMode::Lpc2, false},
        {2, false, flactest::SubframeMode::Fixed2, false},
        {2, true, flactest::SubframeMode::Verbatim, false},
        {2, true, flactest::SubframeMode::Fixed4, false},
        {2, true, flactest::SubframeMode::Lpc2, false},
        {2, true, flactest::SubframeMode::Lpc2, true}, // dynamic totalSamples == 0 path
    };
    for (const auto& tc : cases16)
    {
        INFO("ch=" << tc.channels << " ms=" << tc.midSide << " mode=" << static_cast<int>(tc.mode)
                   << " dyn=" << tc.zeroTotal);
        flactest::FlacSpec spec;
        spec.sampleRate = 44100;
        spec.channels = tc.channels;
        spec.bitsPerSample = 16;
        spec.blockSize = 200;
        spec.midSide = tc.midSide;
        spec.zeroTotalSamples = tc.zeroTotal;
        spec.mode = tc.mode;

        const std::vector<std::vector<std::int32_t>> src =
            tc.channels == 1 ? std::vector<std::vector<std::int32_t>> {mono16}
                             : std::vector<std::vector<std::int32_t>> {stereoL16, stereoR16};
        const auto bytes = flactest::encodeFlac(spec, src);
        MemorySource in(bytes.data(), bytes.size());

        auto infoRes = probeAudio(in);
        REQUIRE(infoRes.ok());
        const auto& info = infoRes.value();
        CHECK(info.container == AudioContainer::Flac);
        CHECK(info.encoding == PcmEncoding::S16);
        CHECK(info.channels == tc.channels);
        CHECK(info.sampleRate == 44100.0);
        CHECK(info.bitsPerSample == 16);
        if (! tc.zeroTotal)
            CHECK(info.frames == kFrames);

        DecodeReport report;
        auto dec = Decoder::decode(in, 44100.0, report);
        REQUIRE(dec.ok());
        const auto& buf = *dec.value().buffer;
        REQUIRE(buf.frames == kFrames);
        REQUIRE(buf.channels == tc.channels);
        REQUIRE(buf.storage == dsp::SampleStorage::Int16);
        REQUIRE(buf.isInt16());
        for (int c = 0; c < tc.channels; ++c)
            for (int i = 0; i < kFrames; ++i)
                CHECK(buf.ch16[c][i] == static_cast<std::int16_t>(src[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)]));
    }

    // 24-bit 44.1 kHz stereo mid-side + LPC -> SampleStorage::Float32 exact 24-bit scaling.
    {
        std::vector<std::int32_t> l24(kFrames), r24(kFrames);
        for (int i = 0; i < kFrames; ++i)
        {
            const double w = 2.0 * 3.14159265358979323846 * 330.0 * static_cast<double>(i) / 44100.0;
            l24[static_cast<std::size_t>(i)] = static_cast<std::int32_t>(std::lround(6000000.0 * std::sin(w)));
            r24[static_cast<std::size_t>(i)] = static_cast<std::int32_t>(std::lround(-4000000.0 * std::cos(w)));
        }
        flactest::FlacSpec spec;
        spec.sampleRate = 44100;
        spec.channels = 2;
        spec.bitsPerSample = 24;
        spec.blockSize = 200;
        spec.midSide = true;
        spec.mode = flactest::SubframeMode::Lpc2;
        const auto bytes = flactest::encodeFlac(spec, {l24, r24});
        MemorySource in(bytes.data(), bytes.size());
        auto infoRes = probeAudio(in);
        REQUIRE(infoRes.ok());
        CHECK(infoRes.value().encoding == PcmEncoding::S24);
        CHECK(infoRes.value().bitsPerSample == 24);
        DecodeReport report;
        auto dec = Decoder::decode(in, 44100.0, report);
        REQUIRE(dec.ok());
        const auto& buf = *dec.value().buffer;
        REQUIRE(buf.storage == dsp::SampleStorage::Float32);
        REQUIRE_FALSE(buf.isInt16());
        REQUIRE(buf.frames == kFrames);
        for (int i = 0; i < kFrames; ++i)
        {
            CHECK(buf.ch[0][i] == Catch::Approx(static_cast<float>(l24[static_cast<std::size_t>(i)]) / 8388608.0f).margin(1e-7f));
            CHECK(buf.ch[1][i] == Catch::Approx(static_cast<float>(r24[static_cast<std::size_t>(i)]) / 8388608.0f).margin(1e-7f));
        }
    }

    // 16-bit and 24-bit 48 kHz FLAC resampled to 44.1 kHz -> SampleStorage::Float32.
    for (const int bps : {16, 24})
    {
        constexpr int kFrames48 = 960;
        std::vector<std::int32_t> s48(kFrames48);
        const double scale = bps == 16 ? 20000.0 : 5000000.0;
        for (int i = 0; i < kFrames48; ++i)
            s48[static_cast<std::size_t>(i)] = static_cast<std::int32_t>(
                std::lround(scale * std::sin(2.0 * 3.14159265358979323846 * 440.0 * static_cast<double>(i) / 48000.0)));
        flactest::FlacSpec spec;
        spec.sampleRate = 48000;
        spec.channels = 1;
        spec.bitsPerSample = bps;
        spec.blockSize = 240;
        spec.mode = flactest::SubframeMode::Fixed2;
        const auto bytes = flactest::encodeFlac(spec, {s48});
        DecodeReport report;
        auto dec = decodeBytes(bytes, 44100.0, report);
        REQUIRE(dec.ok());
        CHECK(report.resampled);
        const auto& buf = *dec.value().buffer;
        CHECK(buf.storage == dsp::SampleStorage::Float32);
        CHECK(buf.sampleRate == 44100.0);
        CHECK(buf.frames > 850);
        CHECK(buf.frames < 920);
        for (std::int64_t i = 0; i < buf.frames; ++i)
            REQUIRE(std::isfinite(buf.sampleAt(0, i)));
    }
}

TEST_CASE("lib.wavwriter: writeSampleBufferWavAtomic round-trips 16/24/32-bit PCM & Float32 with 0 .tmp leftovers",
          "[library][wav][h1]")
{
    libtest::TempDir tmp("wav-h1");
    auto countTmpFiles = [&]() {
        int n = 0;
        for (const auto& entry : std::filesystem::directory_iterator(tmp.dir()))
        {
            if (entry.path().filename().string().find(".tmp-") != std::string::npos)
                ++n;
        }
        return n;
    };

    constexpr std::int64_t kFrames = 256;
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> src16(
        dsp::allocateSampleBuffer(kFrames, 2, 44100.0, dsp::SampleStorage::Int16));
    std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> srcF32(
        dsp::allocateSampleBuffer(kFrames, 2, 44100.0, dsp::SampleStorage::Float32));
    REQUIRE(src16);
    REQUIRE(srcF32);
    for (std::int64_t i = 0; i < kFrames; ++i)
    {
        const float l = 0.75f * static_cast<float>(std::sin(0.07 * static_cast<double>(i)));
        const float r = -0.60f * static_cast<float>(std::cos(0.11 * static_cast<double>(i)));
        dsp::writableChannel16(src16.get(), 0)[i] = static_cast<std::int16_t>(std::lround(l * 32768.0f));
        dsp::writableChannel16(src16.get(), 1)[i] = static_cast<std::int16_t>(std::lround(r * 32768.0f));
        dsp::writableChannel(srcF32.get(), 0)[i] = l;
        dsp::writableChannel(srcF32.get(), 1)[i] = r;
    }

    struct DepthCase
    {
        WavBitDepth depth;
        PcmEncoding expectedEnc;
        int expectedBits;
        bool expectInt16;
        double tol;
    };
    const DepthCase depths[] = {
        {WavBitDepth::Pcm16, PcmEncoding::S16, 16, true, 1.0 / 32768.0},
        {WavBitDepth::Pcm24, PcmEncoding::S24, 24, false, 1.0 / 8388608.0 + 1e-6},
        {WavBitDepth::Pcm32, PcmEncoding::S32, 32, false, 1e-6},
        {WavBitDepth::Float32, PcmEncoding::F32, 32, false, 1e-7},
    };

    for (const auto& dc : depths)
    {
        for (const dsp::SampleBuffer* src : {src16.get(), srcF32.get()})
        {
            const std::filesystem::path file =
                tmp.dir() /
                ("roundtrip_" + std::to_string(dc.expectedBits) + "_" + (src->isInt16() ? "i16" : "f32") + ".wav");
            REQUIRE(writeSampleBufferWavAtomic(file, *src, dc.depth).ok());
            CHECK(countTmpFiles() == 0);

            auto info = probeAudioFile(file);
            REQUIRE(info.ok());
            CHECK(info.value().container == AudioContainer::Wav);
            CHECK(info.value().encoding == dc.expectedEnc);
            CHECK(info.value().bitsPerSample == dc.expectedBits);
            CHECK(info.value().channels == 2);
            CHECK(info.value().sampleRate == 44100.0);
            CHECK(info.value().frames == kFrames);

            auto fs = FileSource::open(file);
            REQUIRE(fs.ok());
            DecodeReport rep;
            auto dec = Decoder::decode(*fs.value(), 44100.0, rep);
            REQUIRE(dec.ok());
            const auto& out = *dec.value().buffer;
            REQUIRE(out.frames == kFrames);
            REQUIRE(out.isInt16() == dc.expectInt16);
            for (int c = 0; c < 2; ++c)
            {
                for (std::int64_t i = 0; i < kFrames; ++i)
                {
                    if (src->isInt16() && dc.depth == WavBitDepth::Pcm16)
                        CHECK(out.ch16[c][i] == src->ch16[c][i]);
                    else
                        CHECK(out.sampleAt(c, i) == Catch::Approx(src->sampleAt(c, i)).margin(dc.tol));
                }
            }
        }
    }

    // Subrange write + failure paths leave 0 .tmp-* files on disk.
    const auto subFile = tmp / "subrange.wav";
    REQUIRE(writeSampleBufferWavAtomic(subFile, *srcF32, WavBitDepth::Float32, 32, 64).ok());
    auto subInfo = probeAudioFile(subFile);
    REQUIRE(subInfo.ok());
    CHECK(subInfo.value().frames == 64);
    CHECK_FALSE(writeSampleBufferWavAtomic(tmp / "empty.wav", *srcF32, WavBitDepth::Pcm16, 100, 0).ok());
    CHECK_FALSE(writeSampleBufferWavAtomic({}, *srcF32, WavBitDepth::Pcm16).ok());
    CHECK(countTmpFiles() == 0);
}
