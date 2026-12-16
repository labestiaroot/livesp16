// PR-D3 worker-thread 4 KiB page pre-touch and overflow-safe RAM caps (services/library):
// behavioral tests only (no source-string checks): link against compiled symbols and assert
// runtime state, counters, and decoder bounds.
#include "LibraryTestAudio.h"

#include "base/threads/ThreadMap.h"
#include "dsp/SampleBuffer.h"
#include "services/library/Decoder.h"
#include "services/library/DiskStreamer.h"
#include "services/library/SamplePool.h"
#include "services/library/Workers.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <vector>

using namespace services::library;
namespace fs = std::filesystem;

namespace
{
fs::path writeSineWav(const fs::path& file, std::int64_t frames, double hz, int channels, double rate)
{
    libtest::Spec s;
    s.channels = channels;
    s.rate = rate;
    s.encoding = PcmEncoding::S16;
    std::vector<std::vector<float>> src;
    for (int c = 0; c < channels; ++c)
        src.push_back(libtest::sine(frames, hz * static_cast<double>(c + 1), rate));
    REQUIRE(libtest::writeFile(file, libtest::encode(s, src)));
    return file;
}

AudioFileInfo makeInfo(std::int64_t frames, int channels, double sampleRate)
{
    AudioFileInfo info;
    info.container = AudioContainer::Wav;
    info.encoding = PcmEncoding::S16;
    info.bigEndian = false;
    info.channels = channels;
    info.sampleRate = sampleRate;
    info.bitsPerSample = 16;
    info.bytesPerFrame = channels * 2;
    info.frames = frames;
    info.dataOffset = 44;
    const std::int64_t bpf = static_cast<std::int64_t>(channels * 2);
    if (frames > 0 && bpf > 0 && frames > std::numeric_limits<std::int64_t>::max() / bpf)
        info.dataBytes = std::numeric_limits<std::int64_t>::max();
    else
        info.dataBytes = frames * bpf;
    info.truncated = false;
    return info;
}
} // namespace

TEST_CASE("d3.pool.pretouch: null and empty inputs touch zero pages safely", "[d3][library][pool]")
{
    CHECK(SamplePool::pretouchPages(nullptr, 0) == 0);
    CHECK(SamplePool::pretouchPages(nullptr, 100) == 0);
    std::uint8_t one = 0xAB;
    CHECK(SamplePool::pretouchPages(&one, 0) == 0);

    std::size_t outBytes = 999;
    dsp::SampleBuffer* empty = dsp::allocateSampleBuffer(0, 1, 44100.0, dsp::SampleStorage::Float32);
    REQUIRE(empty != nullptr);
    CHECK(SamplePool::pretouchSampleBuffer(*empty, &outBytes) == 0);
    CHECK(outBytes == 0);
    dsp::freeSampleBuffer(empty);

    // A buffer with null channel pointers and positive frames must not crash and touches nothing.
    dsp::SampleBuffer nullCh {};
    nullCh.frames = 100;
    nullCh.channels = 2;
    nullCh.sampleRate = 44100.0;
    nullCh.storage = dsp::SampleStorage::Float32;
    nullCh.ch[0] = nullptr;
    nullCh.ch[1] = nullptr;
    nullCh.ch16[0] = nullptr;
    nullCh.ch16[1] = nullptr;
    std::size_t nullBytes = 999;
    CHECK(SamplePool::pretouchSampleBuffer(nullCh, &nullBytes) == 0);
    CHECK(nullBytes == 0);
    CHECK(SamplePool::pretouchSampleBuffer(nullCh, nullptr) == 0);
}

TEST_CASE("d3.pool.pretouch: exact 4 KiB page counts including final byte", "[d3][library][pool]")
{
    // Page-aligned backing so the span [base, base+bytes) covers an exact page count.
    // NOTE: ::aligned_alloc needs GLIBC >= 2.16; alignas storage keeps this GLIBC 2.13 clean.
    alignas(4096) std::array<std::uint8_t, 4096> buf1 {};
    alignas(4096) std::array<std::uint8_t, 8192> buf2 {};
    alignas(4096) std::array<std::uint8_t, 16384> buf4 {};
    void* mem1 = static_cast<void*>(buf1.data());
    REQUIRE(mem1 != nullptr);
    CHECK(SamplePool::pretouchPages(mem1, 1) == 1);
    CHECK(SamplePool::pretouchPages(mem1, 4096) == 1);

    void* mem2 = static_cast<void*>(buf2.data());
    REQUIRE(mem2 != nullptr);
    CHECK(SamplePool::pretouchPages(mem2, 4097) == 2);

    void* mem4 = static_cast<void*>(buf4.data());
    REQUIRE(mem4 != nullptr);
    CHECK(SamplePool::pretouchPages(mem4, 16384) == 4);
    // The final byte is touched: one byte less spans one page fewer only when it crosses back.
    CHECK(SamplePool::pretouchPages(mem4, 8192) == 2);
    CHECK(SamplePool::pretouchPages(mem4, 8193) == 3);
}

TEST_CASE("d3.pool.pretouch: worker decode pre-touches before delivery to caller", "[d3][library][pool]")
{
    libtest::TempDir tmp("d3-pool-pretouch");
    const fs::path file = tmp.dir() / "sine.wav";
    writeSineWav(file, 4410, 440.0, 1, 44100.0);

    Workers workers {2};
    SamplePool pool(workers, SamplePool::Config {});
    CHECK(pool.pretouchedPages() == 0);
    CHECK(pool.pretouchedBytes() == 0);

    bool delivered = false;
    std::uint64_t pagesAtDelivery = 0;
    std::uint64_t bytesAtDelivery = 0;
    const dsp::SampleBuffer* seen = nullptr;
    std::size_t seenPcmBytes = 0;
    pool.request({file, 44100.0}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        REQUIRE(r.ok());
        delivered = true;
        // Counters are already bumped on the worker finish path before this delivery runs.
        pagesAtDelivery = pool.pretouchedPages();
        bytesAtDelivery = pool.pretouchedBytes();
        seen = r.value().get();
        REQUIRE(seen != nullptr);
        const std::size_t elemSize = seen->isInt16() ? sizeof(std::int16_t) : sizeof(float);
        const int ch = seen->channels == 2 ? 2 : 1;
        seenPcmBytes =
            static_cast<std::size_t>(seen->frames) * elemSize * static_cast<std::size_t>(ch);
    });
    workers.drain();
    REQUIRE(delivered);
    REQUIRE(seen != nullptr);
    CHECK(pagesAtDelivery > 0);
    CHECK(bytesAtDelivery > 0);
    CHECK(pool.pretouchedPages() == pagesAtDelivery);
    CHECK(pool.pretouchedBytes() == bytesAtDelivery);
    // Pre-touched payload covers every decoded PCM byte (payload, not header/pad).
    CHECK(bytesAtDelivery >= static_cast<std::uint64_t>(seenPcmBytes));
    // Independent recomputation over the delivered buffer agrees on the byte count.
    std::size_t recomputed = 0;
    const std::size_t recomputedPages = SamplePool::pretouchSampleBuffer(*seen, &recomputed);
    CHECK(recomputedPages > 0);
    CHECK(recomputed == seenPcmBytes);
    CHECK(bytesAtDelivery >= static_cast<std::uint64_t>(recomputed));
}

TEST_CASE("d3.ring.pretouch: StreamRing pre-touch covers pre-roll and ring", "[d3][library][streamer]")
{
    dsp::StreamRing ring;
    std::size_t emptyBytes = 999;
    CHECK(ring.pretouch(&emptyBytes) == 0);
    CHECK(emptyBytes == 0);
    CHECK(ring.pretouch(nullptr) == 0);

    constexpr std::int64_t kFrames = 8192;
    constexpr int kPreRoll = 1024;
    constexpr std::size_t kRingFrames = 2048;
    ring.prepare(kFrames, 2, 44100.0, kPreRoll, kRingFrames);
    std::size_t bytes = 0;
    const std::size_t pages = ring.pretouch(&bytes);
    CHECK(pages > 0);
    CHECK(bytes > 0);
    const std::size_t expectedBytes = (static_cast<std::size_t>(ring.preRollFrames()) * 2 +
                                       ring.ringCapacity() * 2) *
                                      sizeof(std::int16_t);
    CHECK(bytes == expectedBytes);
    // A second call over unchanged buffers reports the same coverage deterministically.
    std::size_t bytes2 = 0;
    CHECK(ring.pretouch(&bytes2) == pages);
    CHECK(bytes2 == bytes);
}

TEST_CASE("d3.streamer.open: openStream pre-touches on load thread before RT consumption",
          "[d3][library][streamer]")
{
    // Streaming threshold is 60 s at 44.1 kHz; use mono U8 to keep the fixture small.
    constexpr std::int64_t kFrames = 2646000 + 4410;
    libtest::TempDir tmp("d3-streamer");
    const fs::path file = tmp.dir() / "long.wav";
    {
        libtest::Spec s;
        s.channels = 1;
        s.rate = 44100.0;
        s.encoding = PcmEncoding::U8;
        std::vector<std::vector<float>> src {libtest::sine(kFrames, 220.0, 44100.0, 0.5)};
        REQUIRE(libtest::writeFile(file, libtest::encode(s, src)));
    }

    DiskStreamer streamer(base::threads::ThreadMap {});
    CHECK(streamer.pretouchedPages() == 0);
    CHECK(streamer.pretouchedBytes() == 0);

    constexpr int kPreRoll = 1024;
    constexpr std::size_t kRingFrames = 2048;
    auto opened = streamer.openStream(file, 44100.0, kPreRoll, kRingFrames);
    REQUIRE(opened.ok());
    auto session = opened.value();
    REQUIRE(session != nullptr);
    // Pre-touched on the load thread before publishing to RT: counters are live at return.
    CHECK(streamer.pretouchedPages() > 0);
    CHECK(streamer.pretouchedBytes() > 0);
    std::size_t ringBytes = 0;
    const std::size_t ringPages = session->ring.pretouch(&ringBytes);
    CHECK(ringPages == streamer.pretouchedPages());
    CHECK(ringBytes == streamer.pretouchedBytes());

    // RT consumption still works after the pre-touch: pre-roll reads immediately with no underrun.
    std::vector<float> outL(256, 0.0f);
    std::vector<float> outR(256, 0.0f);
    const int got = session->ring.readFrames(0, outL.data(), outR.data(), 256);
    CHECK(got == 256);
    CHECK(session->ring.underruns() == 0);
    bool anyNonZero = false;
    for (int i = 0; i < 256; ++i)
    {
        if (outL[static_cast<std::size_t>(i)] != 0.0f)
        {
            anyNonZero = true;
            break;
        }
    }
    CHECK(anyNonZero);

    streamer.closeStream(session);
    CHECK(session->closed.load());
}

TEST_CASE("d3.pool.ramcap: oversized request does not evict cached entries", "[d3][library][pool]")
{
    libtest::TempDir tmp("d3-ramcap");
    const fs::path smallFile = tmp.dir() / "small.wav";
    const fs::path bigFile = tmp.dir() / "big.wav";
    writeSineWav(smallFile, 4000, 440.0, 1, 44100.0);
    writeSineWav(bigFile, 60000, 220.0, 1, 44100.0);

    SamplePool::Config cfg;
    cfg.limitBytes = 64 * 1024;
    cfg.cacheBytes = 64 * 1024;
    Workers workers {2};
    SamplePool pool(workers, cfg);

    SampleHandle kept;
    pool.request({smallFile, 44100.0}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        REQUIRE(r.ok());
        kept = r.value();
    });
    workers.drain();
    REQUIRE(kept.get() != nullptr);
    const std::int64_t residentBefore = pool.residentBytes();
    CHECK(residentBefore > 0);
    CHECK(residentBefore <= pool.limitBytes());
    CHECK(pool.bufferCount() == 1);
    REQUIRE(pool.find(smallFile, 44100.0) != nullptr);
    kept.reset(); // cached but unreferenced: evictable only if room is genuinely needed
    workers.drain();

    bool bigOk = true;
    std::string bigError;
    pool.request({bigFile, 44100.0}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        bigOk = r.ok();
        if (! r)
            bigError = r.error().message;
    });
    workers.drain();
    CHECK_FALSE(bigOk);
    CHECK(bigError == Decoder::kNoMemory);
    // No thrash: the cached small entry survives an oversized request.
    CHECK(pool.find(smallFile, 44100.0) != nullptr);
    CHECK(pool.bufferCount() == 1);
    CHECK(pool.residentBytes() == residentBefore);
    CHECK(pool.residentBytes() <= pool.limitBytes());

    // M-D-06 killer: med.wav (12000 frames) passes the 64 KiB job decode budget
    // but must fail the shrunk 16 KiB makeRoom limit. The mutant (bytes >
    // limitBytes weakened) would admit it and evict/overgrow the pool.
    const fs::path medFile = tmp.dir() / "med.wav";
    writeSineWav(medFile, 12000, 330.0, 1, 44100.0);
    bool medOk = true;
    std::string medError;
    pool.request({medFile, 44100.0}, [&](base::Result<SampleHandle> r, const LoadInfo&) {
        medOk = r.ok();
        if (! r)
            medError = r.error().message;
    });
    pool.setConfig({16 * 1024, 16 * 1024});
    workers.drain();
    CHECK_FALSE(medOk);
    CHECK(medError == Decoder::kNoMemory);
    CHECK(pool.find(smallFile, 44100.0) != nullptr);
    CHECK(pool.bufferCount() == 1);
    CHECK(pool.residentBytes() == residentBefore);
}

TEST_CASE("d3.decoder.bounds: decodedBytes bounds non-finite rates and huge frames", "[d3][library][decoder]")
{
    const double quietNaN = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    AudioFileInfo good = makeInfo(44100, 2, 44100.0);
    const std::size_t normalBytes = Decoder::decodedBytes(good, 44100.0, 0.0);
    CHECK(normalBytes > 0);

    // Non-finite / non-positive file sample rates: 0, not finite, never a huge allocation.
    for (double badRate : {0.0, -1.0, -44100.0, quietNaN, inf})
    {
        AudioFileInfo bad = makeInfo(44100, 2, badRate);
        INFO("file rate " << badRate);
        CHECK(Decoder::decodedBytes(bad, 44100.0, 0.0) == 0);
        CHECK(Decoder::decodedBytes(bad, 44100.0, 1.0) == 0);
    }
    // Non-finite / non-positive engine rates.
    for (double badEngine : {0.0, -1.0, -48000.0, quietNaN, inf})
    {
        INFO("engine rate " << badEngine);
        CHECK(Decoder::decodedBytes(good, badEngine, 0.0) == 0);
    }
    // Bad channel counts.
    for (int badCh : {0, -1})
    {
        AudioFileInfo bad = makeInfo(44100, badCh, 44100.0);
        INFO("channels " << badCh);
        CHECK(Decoder::decodedBytes(bad, 44100.0, 0.0) == 0);
    }
    // Negative frame count never wraps to a large size.
    {
        AudioFileInfo neg = makeInfo(-5, 2, 44100.0);
        CHECK(Decoder::decodedBytes(neg, 44100.0, 0.0) == 0);
    }
    // Non-finite / non-positive preview windows fall back to the full length, never NaN bytes.
    CHECK(Decoder::decodedBytes(good, 44100.0, quietNaN) == normalBytes);
    CHECK(Decoder::decodedBytes(good, 44100.0, inf) == normalBytes);
    CHECK(Decoder::decodedBytes(good, 44100.0, -1.0) == normalBytes);
    CHECK(Decoder::decodedBytes(good, 44100.0, 0.0) == normalBytes);

    // Huge frame counts cannot overflow signed arithmetic into a small buffer size.
    {
        AudioFileInfo huge = makeInfo(std::numeric_limits<std::int64_t>::max(), 2, 44100.0);
        CHECK(Decoder::decodedBytes(huge, 44100.0, 0.0) == 0);
    }
    {
        // 1 GiB-scale payload on the 0-swap i.MX6: either refused (0) or reported large, never wrapped small.
        // S24 forces Float32 storage (native S16 would be ~512 MiB); resampled Float32 is ~1.07 GiB.
        AudioFileInfo big = makeInfo(134217728, 2, 44100.0);
        big.encoding = PcmEncoding::S24;
        big.bitsPerSample = 24;
        const std::size_t bytes = Decoder::decodedBytes(big, 44100.0, 0.0);
        CHECK((bytes == 0 || bytes > (1024ULL * 1024ULL * 1024ULL)));
    }
    // Resampled huge estimate cannot wrap either.
    {
        AudioFileInfo big = makeInfo(60000000, 2, 48000.0);
        const std::size_t bytes = Decoder::decodedBytes(big, 44100.0, 0.0);
        CHECK((bytes == 0 || bytes > (256ULL * 1024ULL * 1024ULL)));
    }
#if APP_RT_CHECKS
    [[maybe_unused]] const bool rtChecksOn = true;
    CHECK(rtChecksOn);
#endif
}
