// A decoded sample in RAM (plan §5.4; audio-engine.md "Sample memory"): one aligned allocation per buffer holding
// this header and the planar channels, each with `pad` zero frames before 0 and after the end, every ch[c] 16-byte
// aligned (vector loads). A mono buffer sets ch[1] = ch[0], so a stereo reader needs no branch.
//
// Life cycle (one immutable object shared by the library pool, the swap slots and the voices):
//   worker          allocateSampleBuffer → fill writableChannel(…) → set contentId → hand to the pool (refs = 0)
//   any thread      retain / release (wait-free, RT-safe; the audio thread only decrements)
//   owner (pool)    freeSampleBuffer once refs == 0 — never on the audio thread. A release that reaches 0 bumps
//                   zeroReleaseCount(), so the owner's collector knows a sweep is worth it (the audio thread never
//                   frees and never touches the allocator).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace dsp
{
enum class SampleStorage : std::uint8_t
{
    Float32 = 0,
    Int16 = 1
};

struct SampleBuffer
{
    static constexpr int pad = 4; // ≥ the widest interpolator's reach; zero-filled before 0 and after frames
    std::int64_t frames;
    std::uint8_t channels;                   // 1 or 2 (more are mixed down on load)
    double sampleRate;                       // = engine rate (resampled on load)
    const float* ch[2];                      // planar, 16-byte aligned, ch[i][-pad … frames+pad) readable (null for Int16)
    const std::int16_t* ch16[2]{nullptr, nullptr}; // planar 16-bit storage when storage == SampleStorage::Int16
    SampleStorage storage = SampleStorage::Float32;
    std::uint64_t contentId;                 // content hash (pool key)
    mutable std::atomic<std::uint32_t> refs; // 0 → the owner's collector frees it

    bool isInt16() const noexcept { return storage == SampleStorage::Int16; }
    float sampleAt(int c, std::int64_t i) const noexcept
    {
        return isInt16() ? static_cast<float>(ch16[c][i]) * (1.0f / 32768.0f) : ch[c][i];
    }
};

void retain(const SampleBuffer*) noexcept;  // RT-safe
void release(const SampleBuffer*) noexcept; // RT-safe; never frees

// A zero-filled buffer of `frames` × `channels` (1 or 2) at `sampleRate`, refs = 0, contentId = 0; nullptr when
// out of memory or the size overflows. Non-real-time threads only.
SampleBuffer* allocateSampleBuffer(std::int64_t frames, int channels, double sampleRate,
                                   SampleStorage storage = SampleStorage::Float32) noexcept;
// The writable channel c of a buffer this module allocated (before it is published).
float* writableChannel(SampleBuffer* buffer, int c) noexcept;
std::int16_t* writableChannel16(SampleBuffer* buffer, int c) noexcept;
// Frees a buffer from allocateSampleBuffer (nullptr is ignored). Precondition: refs == 0, no reader left.
void freeSampleBuffer(const SampleBuffer* buffer) noexcept;
// Bytes the allocation holds (the memory meter counts these).
std::size_t sampleBufferBytes(const SampleBuffer* buffer) noexcept;
std::size_t sampleBufferBytesFor(std::int64_t frames, int channels,
                                 SampleStorage storage = SampleStorage::Float32) noexcept;

// Number of releases (process-wide) that brought a count to 0. Monotonic; collectors compare it with the value of
// their last sweep.
std::uint64_t zeroReleaseCount() noexcept;

// Deleter for std::unique_ptr<SampleBuffer, SampleBufferDeleter> (a buffer not yet published).
struct SampleBufferDeleter
{
    void operator()(const SampleBuffer* b) const noexcept { freeSampleBuffer(b); }
};
} // namespace dsp
