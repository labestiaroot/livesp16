// The capture ring and the sampler's status (ported from v1 core/util/sampling/CaptureHub.h), shared by the engine
// (one writer: the audio thread, engine/taps/SamplingStage) and the sampling services (readers: the recorder thread,
// the take builder's workers, the message thread; services/sampling). It lives in base because both halves include it
// and neither may include the other (tools/lint/check-deps.py).
//
// The hub is created by the services' sampling session (message thread: it allocates the ring) and handed to the
// engine through the bridge's ObjectSwap. Lifetime: an intrusive count (the session holds one reference, the installed
// slot one); the last release() deletes it, never on the audio thread (the swap's retire path runs on the message
// thread).
//
//   CaptureRing   float planar stereo, `capacity` frames, written once per engine block by the audio thread, read by
//                 absolute frame index ("frames written since allocate()"). head() is the release-published write
//                 position; read(from, n) copies [from, from + n) and re-validates the head afterwards (seqlock style):
//                 false when any of it was or may have been overwritten meanwhile (the writer may be one unpublished
//                 write of kMaxWrite frames ahead), or is not written yet.
//   CaptureStatus the sampler's state for the services and the UI: relaxed / release atomics, 32- or 64-bit (lock-free
//                 on the Cortex-A9: ldrexd/strexd, no libatomic). A take is published as {seq, start, end}: the audio
//                 thread writes start / end before it stores the state with release; readers load the state with
//                 acquire.
#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <memory>
#include <new> // rt-ok: allocate() runs on the message thread (std::nothrow)

namespace base::capture
{
// Sampler states (SMP-002): Standby = REC flashing (waiting for the threshold / PLAY / the quantize boundary);
// Recording = REC lit; Done = the take's end is known (the ring may still be filling up to it); Cancelled = REC left
// before the start, or the take dropped — the recorder deletes its part file.
enum class RecState : std::int32_t { Idle, Standby, Recording, Done, Cancelled };
// Live sampling (SMP-020…027): Armed = waits for the next pattern-quantize boundary; Recording; Done = the window is
// complete in the ring (end ≤ head); LoopPending = the take buffer is installed, waits for the next boundary; Looping;
// Overdub = capturing a synced overdub pass of take_.length frames at the next quantized boundary.
enum class LiveState : std::int32_t { Idle, Armed, Recording, Done, LoopPending, Looping, Overdub };

class CaptureRing
{
public:
    static constexpr int kMaxWrite = 4096; // the longest single write (frames): the validation guard of read()
    static_assert(sizeof(float) == sizeof(std::uint32_t));
    static_assert(std::atomic<std::uint32_t>::is_always_lock_free, "CaptureRing samples must be lock-free");

    CaptureRing() = default;
    CaptureRing(const CaptureRing&) = delete;
    CaptureRing& operator= (const CaptureRing&) = delete;

    // Message thread, before the hub is handed to the engine. false = out of memory.
    bool allocate(std::int64_t frames)
    {
        if (frames <= kMaxWrite)
            frames = 2 * kMaxWrite;
        const auto count = static_cast<std::size_t>(frames);
        l_.reset(new (std::nothrow) std::atomic<std::uint32_t>[static_cast<std::size_t>(frames)] {}); // rt-ok: message thread
        r_.reset(new (std::nothrow) std::atomic<std::uint32_t>[static_cast<std::size_t>(frames)] {}); // rt-ok: message thread
        if (! l_ || ! r_)
        {
            l_.reset();
            r_.reset();
            capacity_ = 0;
            return false;
        }
        for (std::size_t i = 0; i < count; ++i)
        {
            l_[i].store(0u, std::memory_order_relaxed);
            r_[i].store(0u, std::memory_order_relaxed);
        }
        capacity_ = frames;
        head_.store(0, std::memory_order_relaxed);
        return true;
    }

    // Audio thread: appends `frames` (≤ kMaxWrite) frames; r null = mono (l on both sides).
    void write(const float* l, const float* r, int frames) noexcept
    {
        if (capacity_ == 0 || frames <= 0 || frames > kMaxWrite)
            return;
        const std::int64_t h = head_.load(std::memory_order_relaxed);
        const auto pos = static_cast<std::size_t>(h % capacity_);
        const auto n = static_cast<std::size_t>(frames);
        const std::size_t first = std::min(n, static_cast<std::size_t>(capacity_) - pos);
        if (r == nullptr)
            r = l;
        copyIn(l_.get(), l, pos, first, n);
        copyIn(r_.get(), r, pos, first, n);
        head_.store(h + frames, std::memory_order_seq_cst);
    }

    // Frames written since allocate() (the next write's absolute index).
    std::int64_t head() const noexcept { return head_.load(std::memory_order_acquire); }
    std::int64_t capacity() const noexcept { return capacity_; }
    // The oldest frame read() still accepts (with the guard for an unpublished write).
    std::int64_t oldest() const noexcept
    {
        const std::int64_t o = head() + kMaxWrite - capacity_;
        return o > 0 ? o : 0;
    }

    // Any thread: copies [from, from + frames) into l / r (either may be null). false = not written yet, or overwritten.
    bool read(std::int64_t from, int frames, float* l, float* r) const noexcept
    {
        if (capacity_ == 0 || frames < 0 || from < 0)
            return false;
        if (frames == 0)
            return true;
        const std::int64_t h1 = head_.load(std::memory_order_acquire);
        if (h1 < from || static_cast<std::int64_t>(frames) > h1 - from || from < h1 + kMaxWrite - capacity_)
            return false;
        const auto pos = static_cast<std::size_t>(from % capacity_);
        const auto n = static_cast<std::size_t>(frames);
        const std::size_t first = std::min(n, static_cast<std::size_t>(capacity_) - pos);
        if (l != nullptr)
            copyOut(l, l_.get(), pos, first, n);
        if (r != nullptr)
            copyOut(r, r_.get(), pos, first, n);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        const std::int64_t h2 = head_.load(std::memory_order_acquire);
        return from >= h2 + kMaxWrite - capacity_; // still valid after the copy
    }

private:
    static void copyIn(std::atomic<std::uint32_t>* dst, const float* src, std::size_t pos, std::size_t first,
                       std::size_t n) noexcept
    {
        for (std::size_t i = 0; i < first; ++i)
            dst[pos + i].store(std::bit_cast<std::uint32_t>(src[i]), std::memory_order_relaxed);
        for (std::size_t i = first; i < n; ++i)
            dst[i - first].store(std::bit_cast<std::uint32_t>(src[i]), std::memory_order_relaxed);
    }
    static void copyOut(float* dst, const std::atomic<std::uint32_t>* src, std::size_t pos, std::size_t first,
                        std::size_t n) noexcept
    {
        for (std::size_t i = 0; i < first; ++i)
            dst[i] = std::bit_cast<float>(src[pos + i].load(std::memory_order_relaxed));
        for (std::size_t i = first; i < n; ++i)
            dst[i] = std::bit_cast<float>(src[i - first].load(std::memory_order_relaxed));
    }

    std::unique_ptr<std::atomic<std::uint32_t>[]> l_, r_;
    std::int64_t capacity_ = 0;
    alignas(64) std::atomic<std::int64_t> head_ {0};
};

struct CaptureStatus
{
    // ---- sampling (SMP-001…005) ----
    std::atomic<std::uint32_t> takeSeq {0};          // +1 at every REC press that enters standby
    std::atomic<std::int32_t> state {0};             // RecState
    std::atomic<std::int64_t> takeStart {-1};        // ring frame of the take's first frame (−1 = not started)
    std::atomic<std::int64_t> takeEnd {-1};          // exclusive end (−1 = still open)
    std::atomic<std::int32_t> takeChannels {2};      // 1 = mono source (LINE IN L or R), 2 = stereo
    std::atomic<std::int32_t> takeTrack {0};         // the target track
    std::atomic<std::int32_t> takeScene {0};
    std::atomic<float> takeBpm {120.0f};             // the sequencer BPM at the start (SMP-007)
    std::atomic<std::int32_t> takeBars {0};          // REC LENGTH bars (0 = OFF: not synced)
    std::atomic<std::int32_t> takeQuantize {0};      // REC QUANTIZE of the take in beats (0 = OFF)
    std::atomic<float> startInBeats {-1.0f};         // standby with REC QUANTIZE: beats to the start (−1 = stopped)
    // ---- live sampling (SMP-020…027) ----
    std::atomic<std::uint32_t> liveSeq {0};          // +1 at every take that starts recording
    std::atomic<std::int32_t> liveState {0};         // LiveState
    std::atomic<std::int64_t> liveStart {-1};        // ring frame of the take window (latency compensated, no nudge)
    std::atomic<std::int64_t> liveLength {0};        // frames (exactly the record length)
    std::atomic<std::int32_t> liveTrack {0}, liveScene {0};
    std::atomic<std::int32_t> liveNudge {0};         // frames, clamped to ±liveMargin (SMP-024)
    std::atomic<std::int32_t> liveMargin {0};        // one beat at the take's tempo (frames)
    std::atomic<float> liveBpm {120.0f};
    std::atomic<float> liveBars {1.0f};              // the record length in bars (1/4 … 8, or MANUAL's measure)
    std::atomic<std::int64_t> loopStartFrame {-1};   // ring frame (transport) of the last loop-after-rec trigger
    std::atomic<std::uint8_t> liveRetro {0};         // 1 = RETRO ring-capture mode enabled
    std::atomic<std::uint8_t> liveOverdub {0};       // 1 = overdub armed, capturing, or completed pass
    // ---- input meter (SMP-003): post-limiter peak of the last block, clip = raw input ≥ full scale ----
    std::atomic<float> peakL {0.0f}, peakR {0.0f};
    std::atomic<std::uint32_t> clips {0};            // blocks with a clipped input since the hub was installed
    std::atomic<std::int32_t> latency {0};           // what the ring's source lags the transport (frames)
    std::atomic<std::int32_t> ringChannels {2};      // 1 = the ring holds a mono source on both sides
    std::atomic<std::uint64_t> blocks {0};           // engine blocks captured (liveness)
};
static_assert(std::atomic<std::int64_t>::is_always_lock_free && std::atomic<float>::is_always_lock_free &&
                  std::atomic<std::uint8_t>::is_always_lock_free,
              "the capture status must not need libatomic");

struct CaptureHub
{
    CaptureRing ring;
    CaptureStatus status;
    double sampleRate = 44100.0;
    mutable std::atomic<std::uint32_t> refs {1}; // the creator's reference

    void retain() const noexcept { refs.fetch_add(1, std::memory_order_relaxed); }
    // Non-real-time threads only: the last release deletes the hub.
    void release() const noexcept
    {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
            delete this; // rt-ok: never on the audio thread (the swap's retire path runs on the message thread)
    }
};

// The swap's destroy function (message thread): gives back the engine's reference.
inline void releaseCaptureHub(const void* hub) noexcept
{
    if (hub != nullptr)
        static_cast<const CaptureHub*>(hub)->release();
}
} // namespace base::capture
