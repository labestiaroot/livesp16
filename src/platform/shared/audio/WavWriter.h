// A streaming RIFF/WAVE writer: 16-bit PCM or 32-bit float, any channel count. close() patches the sizes; on a pipe
// or FIFO (no seek) the header keeps the "unknown length" sizes. Not for real-time threads (stdio).
#pragma once

#include "base/Result.h"

#include <cstdint>
#include <cstdio>
#include <span>
#include <string>

namespace platform::shared
{
enum class WavSampleFormat : std::uint8_t
{
    Pcm16,
    Float32,
};

class WavWriter
{
public:
    WavWriter() = default;
    ~WavWriter();
    WavWriter(const WavWriter&) = delete;
    WavWriter& operator= (const WavWriter&) = delete;

    base::Result<void> open(const std::string& path, int rate, int channels, WavSampleFormat format);
    // Interleaved frames; `samples.size()` must be a multiple of the channel count.
    bool write(std::span<const std::int16_t> samples);
    bool write(std::span<const float> samples);
    base::Result<void> close();

    bool isOpen() const noexcept { return file_ != nullptr; }
    std::uint64_t frames() const noexcept { return dataBytes_ / static_cast<std::uint64_t>(bytesPerFrame()); }

private:
    bool writeHeader(std::uint32_t dataBytes);
    int bytesPerFrame() const noexcept { return channels_ * (format_ == WavSampleFormat::Pcm16 ? 2 : 4); }

    std::FILE* file_ = nullptr;
    std::string path_;
    int rate_ = 0, channels_ = 0;
    WavSampleFormat format_ = WavSampleFormat::Pcm16;
    std::uint64_t dataBytes_ = 0;
    bool failed_ = false;
};
} // namespace platform::shared
