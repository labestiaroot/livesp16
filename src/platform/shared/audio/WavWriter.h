// A streaming RIFF/WAVE writer: 16/24/32-bit PCM or 32-bit float, any channel count. close() patches the sizes;
// on a pipe or FIFO (no seek) the header keeps the "unknown length" sizes. Not for real-time threads (stdio).
// Also provides writeWavAtomic() for H-1 crash-safe writes (temp -> fsync -> atomic rename -> dir sync, 0 leftovers).
#pragma once

#include "base/Result.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <span>
#include <string>

namespace platform::shared
{
enum class WavSampleFormat : std::uint8_t
{
    Pcm16,
    Pcm24,
    Pcm32,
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
    // For Pcm24 (clamped symmetrically to [-8388608, 8388607], packed 3 bytes LE) and Pcm32 (4 bytes LE).
    bool write(std::span<const std::int32_t> samples);
    bool write(std::span<const float> samples);
    base::Result<void> close();

    bool isOpen() const noexcept { return file_ != nullptr; }
    std::uint64_t frames() const noexcept
    {
        const int bpf = bytesPerFrame();
        return bpf > 0 ? dataBytes_ / static_cast<std::uint64_t>(bpf) : 0;
    }

private:
    bool writeHeader(std::uint32_t dataBytes);
    static constexpr int bytesPerSample(WavSampleFormat format) noexcept
    {
        switch (format)
        {
        case WavSampleFormat::Pcm16:
            return 2;
        case WavSampleFormat::Pcm24:
            return 3;
        case WavSampleFormat::Pcm32:
        case WavSampleFormat::Float32:
            return 4;
        }
        return 0;
    }
    int bytesPerFrame() const noexcept { return channels_ * bytesPerSample(format_); }

    std::FILE* file_ = nullptr;
    std::string path_;
    int rate_ = 0, channels_ = 0;
    WavSampleFormat format_ = WavSampleFormat::Pcm16;
    std::uint64_t dataBytes_ = 0;
    bool failed_ = false;
};

// Crash-safe H-1 WAV write: writes to <target>.tmp-<pid>-<nonce>, flushes + fdatasyncs, atomically replaces
// `target`, and syncs the parent directory. Guarantees 0 leftover .tmp files on success or failure.
base::Result<void> writeWavAtomic(const std::filesystem::path& target, int rate, int channels, WavSampleFormat format,
                                  const std::function<bool(WavWriter&)>& fill);
} // namespace platform::shared
