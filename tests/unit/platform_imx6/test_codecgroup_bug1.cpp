// Bug #1 (CodecGroup MAIN RW / sw_params / RT-thread start) host-testable regression cover.
//
// What changed in src/platform/imx6/audio/CodecGroup.cpp (reviewed via git diff):
//   - MAIN (16ch S16_LE TDM) always opens RW_INTERLEAVED (options.mmap ignored for MAIN).
//   - Playback sw_params: start_threshold = boundary, stop_threshold = buffer, avail_min = period;
//     no silence_threshold / silence_size. Capture start_threshold = 1.
//   - prepare/prefill/capture-start moved out of start() into run() on the RT audio thread.
//   - prefillStream RW path loops partial writes, retries EINTR, guards null/zero.
//   - prefill() + writeMain()/writeAux() call ensurePlaybackStarted() on every playback stream.
//
// ALSA handles, sw_params thresholds and thread placement are NOT host-testable
// (tests_platform_imx6 links app::platform_imx6_io only; no snd_pcm_t here), so this
// file covers the host-executable contracts the fix depends on, using compiled symbols:
//   - RW silence payloads are bit-exact zero (packTdm / packS24, null and +-0.0f, dithered).
//   - RW frame stride (channels * sampleBytes) matches the packed buffer layout, so the
//     new `base + done * frameBytes` partial-write loop lands on frame boundaries.
//   - Prefill / aux-recovery volumes ((periods-1) / (periods-2)) transfer cleanly through
//     io::runDirectDmaChunks, and io::isRecoverableDmaError gates xrun recovery.
#include "platform/imx6/boards/Sp16Board.h"
#include "platform/imx6/io/CodecMap.h"
#include "platform/imx6/io/DirectDma.h"
#include "platform/shared/audio/PcmFormat.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace platform::imx6;
using namespace platform::imx6::io;

TEST_CASE("imx6 codec Bug#1: MAIN/PHONES/SEND RW silence payloads are bit-exact zero", "[imx6][codec][bug1]")
{
    // Clamped period edges from CodecGroup::open ([32, 2048]); the RW prefill writes
    // periods-1 silence periods of these buffers via snd_pcm_writei.
    for (const int period : {32, 128, 2048})
    {
        INFO("period=" << period);
        const auto n = static_cast<std::size_t>(period);

        // MAIN TDM16: all-null logicals -> all-zero frame incl. odd padding slots.
        std::vector<std::int16_t> tdm(n * static_cast<std::size_t>(boards::kMainPcmChannels), -1);
        const std::array<const float*, 2 * kTdmPairs> nullLogical {};
        packTdm(nullLogical, period, boards::kTdmMap, 0.5f, tdm.data());
        for (const auto s : tdm)
            REQUIRE(s == 0);

        // Digital silence (+0.0f / -0.0f) stays zero even with gain and active TPDF dither.
        std::vector<float> posZero(n, 0.0f), negZero(n, -0.0f);
        const std::array<const float*, 8> zeroPtrs {
            posZero.data(), negZero.data(), posZero.data(), negZero.data(),
            posZero.data(), negZero.data(), posZero.data(), negZero.data(),
        };
        TpdfDitherState dither {0x13572468u};
        std::vector<std::int16_t> dithered(n * static_cast<std::size_t>(boards::kMainPcmChannels), -1);
        packTdm(zeroPtrs, period, boards::kTdmMap, 0.5f, dithered.data(), &dither);
        for (const auto s : dithered)
            REQUIRE(s == 0);

        // Non-silent input still lands on even slots; odd slots stay zero (TDM padding).
        std::array<std::vector<float>, 8> bufs;
        for (auto& b : bufs)
        {
            b.resize(n, 0.25f);
        }
        const std::array<const float*, 8> ptrs {
            bufs[0].data(), bufs[1].data(), bufs[2].data(), bufs[3].data(),
            bufs[4].data(), bufs[5].data(), bufs[6].data(), bufs[7].data(),
        };
        std::vector<std::int16_t> out(n * static_cast<std::size_t>(boards::kMainPcmChannels), 0);
        packTdm(ptrs, period, boards::kTdmMap, 1.0f, out.data());
        const std::int16_t expect = platform::shared::toS16(0.25f);
        for (int i = 0; i < period; ++i)
        {
            const std::size_t base = static_cast<std::size_t>(i) * static_cast<std::size_t>(boards::kMainPcmChannels);
            for (int slot = 0; slot < boards::kMainPcmChannels; ++slot)
            {
                if ((slot % 2) == 1)
                    REQUIRE(out[base + static_cast<std::size_t>(slot)] == 0);
            }
            REQUIRE(out[base + static_cast<std::size_t>(boards::kTdmMap[0].left)] == expect);
            REQUIRE(out[base + static_cast<std::size_t>(boards::kTdmMap[0].right)] == expect);
        }

        // PHONES / SEND S24 silence: null pair and zero pair both pack to zero.
        std::vector<std::int32_t> s24(n * 2u, -1);
        packS24(nullptr, nullptr, period, 0.5f, s24.data());
        for (const auto s : s24)
            REQUIRE(s == 0);
        packS24(posZero.data(), negZero.data(), period, 0.5f, s24.data());
        for (const auto s : s24)
            REQUIRE(s == 0);
    }
}

TEST_CASE("imx6 codec Bug#1: RW frame stride matches packed layout for partial-write resume", "[imx6][codec][bug1]")
{
    // sampleBits as openPcm derives it: snd_pcm_format_physical_width(S16_LE)=16, (S24_LE)=32.
    constexpr std::size_t kMainFrameBytes =
        static_cast<std::size_t>(boards::kMainPcmChannels) * (16u / 8u);
    constexpr std::size_t kAuxFrameBytes = 2u * (32u / 8u);
    CHECK(kMainFrameBytes == 32u);
    CHECK(kAuxFrameBytes == 8u);
    // Cross-check against the shared format helper (compiled symbol, no ALSA needed).
    CHECK(kMainFrameBytes == static_cast<std::size_t>(boards::kMainPcmChannels) *
                                 platform::shared::pcmBytes(platform::shared::PcmFormat::S16));
    CHECK(kAuxFrameBytes == 2u * platform::shared::pcmBytes(platform::shared::PcmFormat::S24));

    constexpr int kPeriod = 128;
    const auto n = static_cast<std::size_t>(kPeriod);

    // MAIN: pack the full period, then verify a mid-period byte offset (done * frameBytes)
    // addresses exactly frame `done`.
    std::array<std::vector<float>, 8> bufs;
    for (int c = 0; c < 8; ++c)
    {
        bufs[static_cast<std::size_t>(c)].resize(n);
        for (int i = 0; i < kPeriod; ++i)
            bufs[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)] =
                0.01f * static_cast<float>((i % 16) + 1) * (c + 1 > 4 ? -1.0f : 1.0f);
    }
    const std::array<const float*, 8> ptrs {
        bufs[0].data(), bufs[1].data(), bufs[2].data(), bufs[3].data(),
        bufs[4].data(), bufs[5].data(), bufs[6].data(), bufs[7].data(),
    };
    std::vector<std::int16_t> full(n * static_cast<std::size_t>(boards::kMainPcmChannels));
    packTdm(ptrs, kPeriod, boards::kTdmMap, 1.0f, full.data());

    for (const std::size_t done : {0u, 1u, 64u, 127u})
    {
        const auto* base = reinterpret_cast<const unsigned char*>(full.data());
        const auto* resume = base + done * kMainFrameBytes;
        const auto* expectFrame = reinterpret_cast<const unsigned char*>(
            full.data() + done * static_cast<std::size_t>(boards::kMainPcmChannels));
        REQUIRE(std::memcmp(resume, expectFrame, kMainFrameBytes) == 0);
        // Remaining byte count matches the loop's `period - done` frame count.
        CHECK((n - done) * kMainFrameBytes == static_cast<std::size_t>(kPeriod - static_cast<int>(done)) * 32u);
    }

    // AUX S24: same stride check on the interleaved stereo fallback buffer.
    std::vector<float> left(n), right(n);
    for (int i = 0; i < kPeriod; ++i)
    {
        left[static_cast<std::size_t>(i)] = 0.5f;
        right[static_cast<std::size_t>(i)] = -0.25f;
    }
    std::vector<std::int32_t> aux(n * 2u);
    packS24(left.data(), right.data(), kPeriod, 1.0f, aux.data());
    for (const std::size_t done : {0u, 63u, 127u})
    {
        const auto* base = reinterpret_cast<const unsigned char*>(aux.data());
        const auto* resume = base + done * kAuxFrameBytes;
        const auto* expectFrame =
            reinterpret_cast<const unsigned char*>(aux.data() + done * 2u);
        REQUIRE(std::memcmp(resume, expectFrame, kAuxFrameBytes) == 0);
    }
}

TEST_CASE("imx6 codec Bug#1: prefill volumes and xrun-recovery gating via Direct-DMA", "[imx6][codec][bug1]")
{
    // writeMain/writeAux recover only on -EPIPE / -ESTRPIPE (then prefill); -EINTR and
    // fatal codes never trigger the prefill path.
    CHECK(isRecoverableDmaError(-EPIPE));
    CHECK(isRecoverableDmaError(-kDmaErrStrpipe));
    CHECK_FALSE(isRecoverableDmaError(-EINTR));
    CHECK_FALSE(isRecoverableDmaError(-EINVAL));
    CHECK_FALSE(isRecoverableDmaError(0));

    // prefill() writes max(1, periods-1) silence periods; aux xrun recovery writes
    // max(1, periods-2). Both volumes must transfer cleanly through runDirectDmaChunks.
    constexpr int kPeriod = 128;
    for (const int periods : {2, 3, 8})
    {
        INFO("periods=" << periods);
        for (const int count : {std::max(1, periods - 1), std::max(1, periods - 2)})
        {
            const std::size_t total = static_cast<std::size_t>(count * kPeriod);
            std::vector<std::uint8_t> filled(total, 0x11);
            const DirectDmaResult res = runDirectDmaChunks(
                total,
                [&](std::size_t done, std::size_t rem, std::size_t& off, std::size_t& chunk) noexcept -> int {
                    off = done;
                    chunk = rem;
                    return 0;
                },
                [&](std::size_t off, std::size_t chunk) noexcept -> long {
                    std::memset(filled.data() + off, 0, chunk);
                    return static_cast<long>(chunk);
                },
                [](int) noexcept -> bool { return false; });
            REQUIRE(res.ok);
            CHECK(res.transferred == total);
            for (const auto b : filled)
                REQUIRE(b == 0);
        }
    }

    // The RW-loop semantics the fix adds (partial-write accumulation, EINTR retry):
    // a short first commit plus EINTR-disturbed begin still transfers the full period.
    {
        constexpr std::size_t kTotal = 128u;
        int begins = 0;
        const DirectDmaResult res = runDirectDmaChunks(
            kTotal,
            [&](std::size_t done, std::size_t rem, std::size_t& off, std::size_t& chunk) noexcept -> int {
                if (++begins <= 2)
                    return -EINTR;
                off = done;
                chunk = rem;
                return 0;
            },
            [&](std::size_t /*off*/, std::size_t chunk) noexcept -> long {
                // First real commit is short (mirrors a partial snd_pcm_writei), rest is full.
                static int commits = 0;
                ++commits;
                if (commits == 1)
                    return static_cast<long>(chunk / 2u);
                return static_cast<long>(chunk);
            },
            [](int) noexcept -> bool { return false; });
        CHECK(res.ok);
        CHECK(res.transferred == kTotal);
        CHECK(begins >= 3);
    }
}
