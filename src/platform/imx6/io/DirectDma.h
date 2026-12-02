// Pure C++ Direct-DMA helpers and DSI-DEADLOCK / RED-09 teardown ordering for the SP-16 ALSA codecs.
// Header-only, zero <alsa/asoundlib.h> dependency so host unit tests and armel builds include it cleanly.
#pragma once

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <type_traits>

namespace platform::imx6::io
{
// RED-09 / DSI-DEADLOCK slave-first teardown order across the three i.MX6 SSI audio domains:
//   pcmC1D1c (Return) -> pcmC1D1p (Send) -> pcmC1D0c (LineIn) -> pcmC1D0p (Phones) -> pcmC0D0p (Main)
enum class PcmCloseSlot : std::uint8_t
{
    Return,
    Send,
    LineIn,
    Phones,
    Main
};

inline constexpr std::array<PcmCloseSlot, 5> kSlaveFirstCloseOrder {
    PcmCloseSlot::Return,
    PcmCloseSlot::Send,
    PcmCloseSlot::LineIn,
    PcmCloseSlot::Phones,
    PcmCloseSlot::Main,
};

#ifdef ESTRPIPE
inline constexpr int kDmaErrStrpipe = ESTRPIPE;
#else
inline constexpr int kDmaErrStrpipe = 86;
#endif

// Portable mirror of snd_pcm_channel_area_t (address + bit offset + bit stride per frame).
struct DmaChannelArea
{
    const void* addr = nullptr;
    unsigned first = 0; // bit offset of first sample
    unsigned step = 0;  // bit distance between consecutive frames
};

// Checks whether a single interleaved DMA channel area is valid, byte-aligned, and tightly interleaved.
[[nodiscard]] constexpr bool isContiguousInterleavedArea(const void* addr, unsigned first, unsigned step,
                                                         unsigned channels, unsigned sampleBits) noexcept
{
    if (addr == nullptr || channels == 0u || sampleBits == 0u)
        return false;
    if ((first % 8u) != 0u || (sampleBits % 8u) != 0u)
        return false;
    if (channels > std::numeric_limits<unsigned>::max() / sampleBits)
        return false;
    return step == sampleBits * channels;
}

[[nodiscard]] constexpr bool isContiguousInterleavedArea(const DmaChannelArea& area, unsigned channels,
                                                         unsigned sampleBits) noexcept
{
    return isContiguousInterleavedArea(area.addr, area.first, area.step, channels, sampleBits);
}

// Validates that `areas[0..channels)` form a contiguous interleaved frame layout with ch[c] at base + c * sampleBytes.
[[nodiscard]] inline bool isContiguousInterleavedArea(std::span<const DmaChannelArea> areas, unsigned channels,
                                                      unsigned sampleBits) noexcept
{
    if (channels == 0u || areas.size() < channels)
        return false;
    const auto& ch0 = areas[0];
    if (! isContiguousInterleavedArea(ch0.addr, ch0.first, ch0.step, channels, sampleBits))
        return false;
    const auto* const base = static_cast<const std::uint8_t*>(ch0.addr) + (ch0.first / 8u);
    const std::size_t sampleBytes = static_cast<std::size_t>(sampleBits / 8u);
    for (unsigned c = 1u; c < channels; ++c)
    {
        const auto& ch = areas[c];
        if (! isContiguousInterleavedArea(ch.addr, ch.first, ch.step, channels, sampleBits))
            return false;
        const auto* const chBase = static_cast<const std::uint8_t*>(ch.addr) + (ch.first / 8u);
        if (chBase != base + static_cast<std::size_t>(c) * sampleBytes)
            return false;
    }
    return true;
}

// Returns the byte-aligned frame pointer at `offsetFrames` within an interleaved DMA ring area.
[[nodiscard]] inline void* interleavedRingFrame(void* addr, unsigned firstBits, unsigned stepBits,
                                                std::size_t offsetFrames) noexcept
{
    return static_cast<std::uint8_t*>(addr) + (firstBits / 8u) + offsetFrames * (stepBits / 8u);
}

[[nodiscard]] inline const void* interleavedRingFrame(const void* addr, unsigned firstBits, unsigned stepBits,
                                                      std::size_t offsetFrames) noexcept
{
    return static_cast<const std::uint8_t*>(addr) + (firstBits / 8u) + offsetFrames * (stepBits / 8u);
}

[[nodiscard]] constexpr bool isRecoverableDmaError(int err) noexcept
{
    return err == -EPIPE || err == -kDmaErrStrpipe;
}

struct DirectDmaResult
{
    bool ok = false;
    int error = 0;
    std::size_t transferred = 0;

    explicit constexpr operator bool() const noexcept { return ok; }
};

// Executes a Direct-DMA ring transfer of `totalFrames`, handling ring-buffer wraps, short commits, -EINTR retries,
// and -EPIPE / -ESTRPIPE recovery callbacks deterministically.
//
// Callback contracts:
//   beginFn(doneFrames, remainingFrames, outOffset, outChunkFrames) -> int
//     Returns 0 on success (with 0 < outChunkFrames <= remainingFrames), or negative errno (-EPIPE, -ESTRPIPE, -EINTR, -EAGAIN, ...).
//   commitFn(offset, chunkFrames) -> signed frame count (>= 0 committed, or negative errno)
//   recoverFn(err) -> bool (true if recovered and transfer should continue, false if unrecoverable)
template <typename BeginFn, typename CommitFn, typename RecoverFn>
DirectDmaResult runDirectDmaChunks(std::size_t totalFrames, BeginFn&& beginFn, CommitFn&& commitFn,
                                     RecoverFn&& recoverFn) noexcept
{
    static_assert(std::is_same_v<std::invoke_result_t<RecoverFn&, int>, bool>,
                  "recoverFn(int) must return bool");

    if (totalFrames == 0u)
        return {true, 0, 0u};

    constexpr unsigned kMaxConsecutiveStalls = 16u;
    std::size_t done = 0u;
    unsigned consecutiveStalls = 0u;

    while (done < totalFrames)
    {
        const std::size_t remaining = totalFrames - done;
        std::size_t offset = 0u;
        std::size_t chunkFrames = 0u;

        const int beginErr = beginFn(done, remaining, offset, chunkFrames);
        if (beginErr < 0)
        {
            if (beginErr == -EINTR)
            {
                if (++consecutiveStalls > kMaxConsecutiveStalls)
                    return {false, beginErr, done};
                continue;
            }
            if (isRecoverableDmaError(beginErr))
            {
                if (++consecutiveStalls > kMaxConsecutiveStalls || ! recoverFn(beginErr))
                    return {false, beginErr, done};
                continue;
            }
            return {false, beginErr, done};
        }

        if (chunkFrames == 0u)
            return {false, -EAGAIN, done};
        if (chunkFrames > remaining)
            return {false, -EINVAL, done};

        const auto committed = commitFn(offset, chunkFrames);
        if (committed < 0)
        {
            const int commitErr = static_cast<int>(committed);
            if (commitErr == -EINTR)
            {
                if (++consecutiveStalls > kMaxConsecutiveStalls)
                    return {false, commitErr, done};
                continue;
            }
            if (isRecoverableDmaError(commitErr))
            {
                if (++consecutiveStalls > kMaxConsecutiveStalls || ! recoverFn(commitErr))
                    return {false, commitErr, done};
                continue;
            }
            return {false, commitErr, done};
        }

        const auto committedFrames = static_cast<std::size_t>(committed);
        if (committedFrames > chunkFrames)
            return {false, -EIO, done};
        if (committedFrames == 0u)
        {
            if (++consecutiveStalls > kMaxConsecutiveStalls)
                return {false, -EIO, done};
            continue;
        }

        done += committedFrames;
        consecutiveStalls = 0u;
    }

    return {true, 0, done};
}
} // namespace platform::imx6::io
