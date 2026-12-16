// Hybrid pre-roll + SPSC planar int16_t ring buffer for zero-latency disk streaming (PR-04 C13b).
//
// Pre-roll frames [0 .. preRollFrames) live in dedicated planar int16_t RAM vectors filled at stream open, giving
// zero-latency trigger starts even before the ring has warmed or while a seek is in flight. Remaining frames
// [preRollFrames .. totalFrames) stream through a lock-free SPSC power-of-2 ring fed on Role::Stream (Core 2) and
// read on the audio thread (Core 3), with producer, consumer, and seek-request atomics isolated on separate
// kCacheLine cache lines to prevent false sharing across ARM Cortex-A9 SCU lines.
//
// Real-time consumer methods (readFrames, requestSeek, accessors) perform zero allocations and zero locks.
#pragma once

#include "base/Compiler.h"
#include "base/simd/F32x4.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace dsp
{
class StreamRing
{
public:
    static constexpr int kDefaultPreRollFrames = 11264;       // ~256 ms at 44.1 kHz
    static constexpr std::size_t kDefaultRingFrames = 65536;  // ~1.48 s at 44.1 kHz stereo planar int16_t (256 KiB)

    // Allocates planar int16_t pre-roll and ring buffers; non-real-time threads only.
    void prepare(std::int64_t totalFrames, int channels, double sampleRate,
                 int preRollFrames = kDefaultPreRollFrames, std::size_t ringFrames = kDefaultRingFrames)
    {
        totalFrames_ = std::max<std::int64_t>(0, totalFrames);
        channels_ = channels == 2 ? 2 : 1;
        sampleRate_ = (std::isfinite(sampleRate) && sampleRate > 0.0) ? sampleRate : 44100.0;
        const std::int64_t clampedPre = std::clamp<std::int64_t>(preRollFrames, 0, totalFrames_);
        preRollFrames_ = static_cast<int>(clampedPre);
        preRollFilled_ = 0;

        std::size_t cap = std::max<std::size_t>(ringFrames, 2);
        if (! std::has_single_bit(cap))
            cap = std::bit_ceil(cap);
        ringCapacity_ = cap;
        ringMask_ = cap - 1;

        preRollL_.assign(static_cast<std::size_t>(preRollFrames_), 0); // rt-ok: non-RT prepare
        ringL_.assign(ringCapacity_, 0);                               // rt-ok: non-RT prepare
        if (channels_ == 2)
        {
            preRollR_.assign(static_cast<std::size_t>(preRollFrames_), 0); // rt-ok: non-RT prepare
            ringR_.assign(ringCapacity_, 0);                               // rt-ok: non-RT prepare
        }
        else
        {
            preRollR_.clear();
            ringR_.clear();
        }

        writePos_.store(0, std::memory_order_relaxed);
        readPos_.store(0, std::memory_order_relaxed);
        ringBaseFrame_.store(preRollFrames_, std::memory_order_relaxed);
        activeSeekGen_.store(0, std::memory_order_relaxed);
        seekGen_.store(0, std::memory_order_relaxed);
        seekTarget_.store(0, std::memory_order_relaxed);
        underruns_.store(0, std::memory_order_relaxed);
    }

    // ---- Producer API (open setup / Role::Stream thread) ----

    void writePreRoll(const std::int16_t* l, const std::int16_t* r, int count) noexcept
    {
        if (count <= 0 || preRollFilled_ >= preRollFrames_)
            return;
        const int take = std::min(count, preRollFrames_ - preRollFilled_);
        if (l != nullptr)
            std::memcpy(preRollL_.data() + preRollFilled_, l, static_cast<std::size_t>(take) * sizeof(std::int16_t));
        if (channels_ == 2 && r != nullptr)
            std::memcpy(preRollR_.data() + preRollFilled_, r, static_cast<std::size_t>(take) * sizeof(std::int16_t));
        preRollFilled_ += take;
    }

    std::size_t writableFrames() const noexcept
    {
        const std::int64_t wp = writePos_.load(std::memory_order_relaxed);
        const std::int64_t rp = readPos_.load(std::memory_order_acquire);
        const std::int64_t used = wp - rp;
        if (used <= 0)
            return ringCapacity_;
        const auto cap = static_cast<std::int64_t>(ringCapacity_);
        return used >= cap ? 0u : static_cast<std::size_t>(cap - used);
    }

    std::size_t writeChunk(const std::int16_t* l, const std::int16_t* r, std::size_t count) noexcept
    {
        const std::size_t take = std::min(count, writableFrames());
        if (take == 0 || ringCapacity_ == 0)
            return 0;
        const std::int64_t wp = writePos_.load(std::memory_order_relaxed);
        const std::size_t idx = static_cast<std::size_t>(wp) & ringMask_;
        const std::size_t first = std::min(take, ringCapacity_ - idx);
        const std::size_t second = take - first;
        if (l != nullptr)
        {
            std::memcpy(ringL_.data() + idx, l, first * sizeof(std::int16_t));
            if (second > 0)
                std::memcpy(ringL_.data(), l + first, second * sizeof(std::int16_t));
        }
        else
        {
            std::memset(ringL_.data() + idx, 0, first * sizeof(std::int16_t));
            if (second > 0)
                std::memset(ringL_.data(), 0, second * sizeof(std::int16_t));
        }
        if (channels_ == 2)
        {
            if (r != nullptr)
            {
                std::memcpy(ringR_.data() + idx, r, first * sizeof(std::int16_t));
                if (second > 0)
                    std::memcpy(ringR_.data(), r + first, second * sizeof(std::int16_t));
            }
            else
            {
                std::memset(ringR_.data() + idx, 0, first * sizeof(std::int16_t));
                if (second > 0)
                    std::memset(ringR_.data(), 0, second * sizeof(std::int16_t));
            }
        }
        writePos_.store(wp + static_cast<std::int64_t>(take), std::memory_order_release);
        return take;
    }

    bool pollSeek(std::int64_t& outFramePos, std::uint64_t& outGen) const noexcept
    {
        const std::uint64_t gen = seekGen_.load(std::memory_order_acquire);
        if (gen == activeSeekGen_.load(std::memory_order_relaxed))
            return false;
        outFramePos = seekTarget_.load(std::memory_order_acquire);
        outGen = seekGen_.load(std::memory_order_acquire);
        if (outGen != gen)
            outFramePos = seekTarget_.load(std::memory_order_acquire);
        return true;
    }

    void resetAfterSeek(std::int64_t startFrame, std::uint64_t gen) noexcept
    {
        readPos_.store(0, std::memory_order_relaxed);
        writePos_.store(0, std::memory_order_relaxed);
        ringBaseFrame_.store(startFrame, std::memory_order_relaxed);
        activeSeekGen_.store(gen, std::memory_order_release);
    }

    // ---- Consumer RT audio API (Core 3; wait-free, zero allocations) ----

    // Fills `frames` samples into outL/outR starting at `framePos` (zero-filling any out-of-range, seek-miss, or
    // underrun tail). Returns the number of valid sample frames read from pre-roll and ring.
    int readFrames(std::int64_t framePos, float* outL, float* outR, int frames) noexcept
    {
        if (frames <= 0)
            return 0;

        int outOffset = 0;
        int remaining = frames;
        if (framePos < 0)
        {
            const int leadZero = static_cast<int>(std::min<std::int64_t>(remaining, -framePos));
            zeroRange(outL, outR, 0, leadZero);
            outOffset += leadZero;
            framePos += leadZero;
            remaining -= leadZero;
        }
        if (remaining <= 0 || framePos >= totalFrames_)
        {
            if (remaining > 0)
                zeroRange(outL, outR, outOffset, remaining);
            return 0;
        }

        const int validTotal = static_cast<int>(std::min<std::int64_t>(remaining, totalFrames_ - framePos));
        const int eofZero = remaining - validTotal;
        int validLeft = validTotal;
        int readCount = 0;

        // 1. Zero-latency pre-roll [0 .. preRollFrames_).
        if (framePos < preRollFrames_ && validLeft > 0)
        {
            const int takePre = static_cast<int>(std::min<std::int64_t>(validLeft, preRollFrames_ - framePos));
            emitConverted(preRollL_.data() + framePos,
                          channels_ == 2 ? preRollR_.data() + framePos : nullptr,
                          outL, outR, outOffset, takePre);
            outOffset += takePre;
            framePos += takePre;
            validLeft -= takePre;
            readCount += takePre;
        }

        // 2. SPSC ring [preRollFrames_ .. totalFrames_).
        if (validLeft > 0)
        {
            const std::uint64_t reqGen = seekGen_.load(std::memory_order_acquire);
            const std::uint64_t actGen = activeSeekGen_.load(std::memory_order_acquire);
            if (reqGen != actGen)
            {
                zeroRange(outL, outR, outOffset, validLeft);
                underruns_.fetch_add(1, std::memory_order_relaxed);
                outOffset += validLeft;
            }
            else
            {
                const std::int64_t base = ringBaseFrame_.load(std::memory_order_acquire);
                const std::int64_t rp = readPos_.load(std::memory_order_relaxed);
                const std::int64_t wp = writePos_.load(std::memory_order_acquire);
                const std::int64_t ringCur = base + rp;
                const std::int64_t ringEnd = base + wp;
                if (framePos < ringCur || framePos >= ringEnd || ringCapacity_ == 0)
                {
                    zeroRange(outL, outR, outOffset, validLeft);
                    underruns_.fetch_add(1, std::memory_order_relaxed);
                    outOffset += validLeft;
                }
                else
                {
                    const std::int64_t rpAt = rp + (framePos - ringCur);
                    const int avail = static_cast<int>(std::min<std::int64_t>(validLeft, wp - rpAt));
                    const std::size_t idx = static_cast<std::size_t>(rpAt) & ringMask_;
                    const int first = static_cast<int>(std::min<std::size_t>(static_cast<std::size_t>(avail),
                                                                             ringCapacity_ - idx));
                    const int second = avail - first;
                    emitConverted(ringL_.data() + idx, channels_ == 2 ? ringR_.data() + idx : nullptr,
                                  outL, outR, outOffset, first);
                    if (second > 0)
                        emitConverted(ringL_.data(), channels_ == 2 ? ringR_.data() : nullptr,
                                      outL, outR, outOffset + first, second);
                    readPos_.store(rpAt + avail, std::memory_order_release);
                    readCount += avail;
                    outOffset += avail;
                    const int shortBy = validLeft - avail;
                    if (shortBy > 0)
                    {
                        zeroRange(outL, outR, outOffset, shortBy);
                        underruns_.fetch_add(1, std::memory_order_relaxed);
                        outOffset += shortBy;
                    }
                }
            }
        }

        if (eofZero > 0)
            zeroRange(outL, outR, outOffset, eofZero);
        return readCount;
    }

    void requestSeek(std::int64_t framePos) noexcept
    {
        const std::int64_t clamped = std::clamp<std::int64_t>(framePos, 0, totalFrames_);
        seekTarget_.store(clamped, std::memory_order_release);
        seekGen_.fetch_add(1, std::memory_order_acq_rel);
    }

    // ---- Accessors ----

    // Worker/load-thread page pre-touch (ERR-12 compliant: faults every 4 KiB page of pre-roll and ring buffers
    // without future page-locking). Returns total pages touched.
    std::size_t pretouch(std::size_t* outBytes = nullptr) const noexcept
    {
        constexpr std::size_t kPageSize = 4096;
        auto touchVec = [](const std::vector<std::int16_t>& v, std::size_t& bytesAcc) noexcept -> std::size_t {
            if (v.empty())
                return 0;
            const std::size_t bytes = v.size() * sizeof(std::int16_t);
            bytesAcc += bytes;
            const auto* p = reinterpret_cast<const volatile std::uint8_t*>(v.data());
            const std::uintptr_t startAddr = reinterpret_cast<std::uintptr_t>(v.data());
            std::uint8_t sink = p[0];
            std::size_t pages = 1;
            const std::size_t firstStep = kPageSize - static_cast<std::size_t>(startAddr & (kPageSize - 1));
            for (std::size_t off = firstStep; off < bytes; off += kPageSize)
            {
                sink ^= p[off];
                ++pages;
            }
            (void) sink;
            return pages;
        };
        std::size_t bytes = 0;
        std::size_t pages = 0;
        pages += touchVec(preRollL_, bytes);
        pages += touchVec(preRollR_, bytes);
        pages += touchVec(ringL_, bytes);
        pages += touchVec(ringR_, bytes);
        if (outBytes != nullptr)
            *outBytes = bytes;
        return pages;
    }

    std::int64_t totalFrames() const noexcept { return totalFrames_; }
    int preRollFrames() const noexcept { return preRollFrames_; }
    std::size_t ringCapacity() const noexcept { return ringCapacity_; }
    int channels() const noexcept { return channels_; }
    double sampleRate() const noexcept { return sampleRate_; }
    std::uint64_t underruns() const noexcept { return underruns_.load(std::memory_order_relaxed); }
    std::int64_t ringBaseFrame() const noexcept { return ringBaseFrame_.load(std::memory_order_acquire); }

    std::size_t availableToRead() const noexcept
    {
        const std::int64_t wp = writePos_.load(std::memory_order_acquire);
        const std::int64_t rp = readPos_.load(std::memory_order_relaxed);
        return wp > rp ? static_cast<std::size_t>(wp - rp) : 0u;
    }

private:
    static void zeroRange(float* outL, float* outR, int offset, int count) noexcept
    {
        if (count <= 0)
            return;
        const auto bytes = static_cast<std::size_t>(count) * sizeof(float);
        if (outL != nullptr)
            std::memset(outL + offset, 0, bytes);
        if (outR != nullptr)
            std::memset(outR + offset, 0, bytes);
    }

    static void convertS16ToF32(const std::int16_t* src, float* dst, int count) noexcept
    {
        int k = 0;
        for (; k + 4 <= count; k += 4)
            base::simd::F32x4::loadS16(src + k).store(dst + k);
        constexpr float kScale = 1.0f / 32768.0f;
        for (; k < count; ++k)
            dst[k] = static_cast<float>(src[k]) * kScale;
    }

    void emitConverted(const std::int16_t* srcL, const std::int16_t* srcR, float* outL, float* outR, int offset,
                       int count) const noexcept
    {
        if (count <= 0)
            return;
        if (outL != nullptr)
            convertS16ToF32(srcL, outL + offset, count);
        if (outR != nullptr)
        {
            if (channels_ == 2 && srcR != nullptr)
                convertS16ToF32(srcR, outR + offset, count);
            else if (outL != nullptr)
                std::memcpy(outR + offset, outL + offset, static_cast<std::size_t>(count) * sizeof(float));
            else
                convertS16ToF32(srcL, outR + offset, count);
        }
    }

    std::int64_t totalFrames_ = 0;
    int preRollFrames_ = 0;
    int preRollFilled_ = 0;
    std::size_t ringCapacity_ = 0;
    std::size_t ringMask_ = 0;
    int channels_ = 1;
    double sampleRate_ = 44100.0;

    std::vector<std::int16_t> preRollL_;
    std::vector<std::int16_t> preRollR_;
    std::vector<std::int16_t> ringL_;
    std::vector<std::int16_t> ringR_;

    // Producer-owned cache line (Core 2: Role::Stream)
    alignas(kCacheLine) std::atomic<std::int64_t> writePos_ {0};
    std::atomic<std::int64_t> ringBaseFrame_ {0};
    std::atomic<std::uint64_t> activeSeekGen_ {0};

    // Consumer-owned cache line (Core 3: audio thread)
    alignas(kCacheLine) std::atomic<std::int64_t> readPos_ {0};
    std::atomic<std::uint64_t> underruns_ {0};

    // Seek-request cache line (written by consumer, polled by producer)
    alignas(kCacheLine) std::atomic<std::uint64_t> seekGen_ {0};
    std::atomic<std::int64_t> seekTarget_ {0};
};
} // namespace dsp
