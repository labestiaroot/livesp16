// dsp::retain / release and the buffer storage (SampleBuffer.h).
#include "dsp/SampleBuffer.h"

#include <cassert>
#include <cstddef>
#include <cstring>
#include <limits>
#include <new> // rt-ok: allocation lives on worker threads (allocateSampleBuffer / freeSampleBuffer)

namespace dsp
{
namespace
{
constexpr std::size_t kAlign = 16;
constexpr std::size_t kFloatsPerAlign = kAlign / sizeof(float);
constexpr std::size_t kShortsPerAlign = kAlign / sizeof(std::int16_t);
constexpr int kPad16 = 8; // 8 int16_t elements = 16 bytes (>= SampleBuffer::pad)
static_assert(SampleBuffer::pad % kFloatsPerAlign == 0, "pad keeps ch[c] 16-byte aligned");
static_assert(kPad16 >= SampleBuffer::pad && kPad16 % kShortsPerAlign == 0, "pad16 keeps ch16[c] 16-byte aligned");

// The allocation: this header, then channel 0 [pad | frames | pad, rounded to 16 bytes], then channel 1.
struct alignas(kAlign) Block
{
    SampleBuffer buffer;
    std::size_t bytes;
    std::size_t stride; // elements per channel (float or int16_t), a multiple of 16 bytes
};
static_assert(offsetof(Block, buffer) == 0, "a SampleBuffer* is its Block*");
constexpr std::size_t kHeader = (sizeof(Block) + kAlign - 1) / kAlign * kAlign;

std::atomic<std::uint64_t> zeroReleases{0};

std::size_t strideFor(std::int64_t frames, SampleStorage storage) noexcept
{
    if (storage == SampleStorage::Int16)
    {
        const auto f = static_cast<std::size_t>(frames) + 2 * kPad16;
        return (f + kShortsPerAlign - 1) / kShortsPerAlign * kShortsPerAlign;
    }
    const auto f = static_cast<std::size_t>(frames) + 2 * SampleBuffer::pad;
    return (f + kFloatsPerAlign - 1) / kFloatsPerAlign * kFloatsPerAlign;
}

Block* blockOf(const SampleBuffer* b) noexcept
{
    return static_cast<Block*>(static_cast<void*>(const_cast<SampleBuffer*>(b))); // offset 0, Block-aligned
}
} // namespace

void retain(const SampleBuffer* b) noexcept
{
    if (b != nullptr)
        b->refs.fetch_add(1, std::memory_order_relaxed);
}

void release(const SampleBuffer* b) noexcept
{
    if (b == nullptr)
        return;
    const std::uint32_t before = b->refs.fetch_sub(1, std::memory_order_acq_rel);
    assert(before > 0 && "release without a matching retain");
    if (before == 1)
        zeroReleases.fetch_add(1, std::memory_order_release); // the owner's collector frees it (never this thread)
}

std::uint64_t zeroReleaseCount() noexcept
{
    return zeroReleases.load(std::memory_order_acquire);
}

std::size_t sampleBufferBytesFor(std::int64_t frames, int channels, SampleStorage storage) noexcept
{
    if (frames < 0 || channels < 1 || channels > 2)
        return 0;
    constexpr auto maxFrames = static_cast<std::int64_t>(std::numeric_limits<std::size_t>::max() / 16);
    if (frames > maxFrames)
        return 0;
    const std::size_t stride = strideFor(frames, storage);
    const std::size_t elemSize = storage == SampleStorage::Int16 ? sizeof(std::int16_t) : sizeof(float);
    return kHeader + stride * elemSize * static_cast<std::size_t>(channels);
}

SampleBuffer* allocateSampleBuffer(std::int64_t frames, int channels, double sampleRate, SampleStorage storage) noexcept
{
    const std::size_t bytes = sampleBufferBytesFor(frames, channels, storage);
    if (bytes == 0)
        return nullptr;
    void* memory = ::operator new(bytes, std::align_val_t{kAlign}, std::nothrow); // rt-ok: worker thread
    if (memory == nullptr)
        return nullptr;
    auto* block = new (memory) Block{}; // rt-ok: placement new into the block just allocated
    block->bytes = bytes;
    block->stride = strideFor(frames, storage);
    unsigned char* raw = static_cast<unsigned char*>(memory) + kHeader; // 16-aligned
    const std::size_t elemSize = storage == SampleStorage::Int16 ? sizeof(std::int16_t) : sizeof(float);
    std::memset(raw, 0, block->stride * elemSize * static_cast<std::size_t>(channels));
    SampleBuffer& b = block->buffer;
    b.frames = frames;
    b.channels = static_cast<std::uint8_t>(channels);
    b.sampleRate = sampleRate;
    b.storage = storage;
    if (storage == SampleStorage::Int16)
    {
        auto* data = static_cast<std::int16_t*>(static_cast<void*>(raw));
        b.ch[0] = b.ch[1] = nullptr;
        b.ch16[0] = data + kPad16;
        b.ch16[1] = channels == 2 ? data + block->stride + kPad16 : b.ch16[0];
    }
    else
    {
        auto* data = static_cast<float*>(static_cast<void*>(raw));
        b.ch16[0] = b.ch16[1] = nullptr;
        b.ch[0] = data + SampleBuffer::pad;
        b.ch[1] = channels == 2 ? data + block->stride + SampleBuffer::pad : b.ch[0];
    }
    b.contentId = 0;
    b.refs.store(0, std::memory_order_relaxed);
    return &b;
}

float* writableChannel(SampleBuffer* b, int c) noexcept
{
    return b != nullptr && ! b->isInt16() && c >= 0 && c < b->channels ? const_cast<float*>(b->ch[c]) : nullptr;
}

std::int16_t* writableChannel16(SampleBuffer* b, int c) noexcept
{
    return b != nullptr && b->isInt16() && c >= 0 && c < b->channels ? const_cast<std::int16_t*>(b->ch16[c]) : nullptr;
}

void freeSampleBuffer(const SampleBuffer* b) noexcept
{
    if (b == nullptr)
        return;
    assert(b->refs.load(std::memory_order_acquire) == 0 && "freeing a buffer that is still referenced");
    Block* block = blockOf(b);
    block->~Block();
    ::operator delete(static_cast<void*>(block), std::align_val_t{kAlign}); // rt-ok: owner's collector thread
}

std::size_t sampleBufferBytes(const SampleBuffer* b) noexcept
{
    return b != nullptr ? blockOf(b)->bytes : 0;
}
} // namespace dsp
