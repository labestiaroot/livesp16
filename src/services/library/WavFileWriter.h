// Crash-safe H-1 WAV writer for dsp::SampleBuffer (16/24/32-bit PCM or 32-bit IEEE float).
// Writes <target>.tmp-<pid>-<nonce>, flushes + fdatasyncs, atomically replaces target, and syncs parent directory.
#pragma once

#include "base/Result.h"
#include "dsp/SampleBuffer.h"

#include <cstdint>
#include <filesystem>

namespace services::library
{
enum class WavBitDepth : std::uint8_t
{
    Pcm16,
    Pcm24,
    Pcm32,
    Float32,
};

// Atomically writes `buffer` (or [startFrame, startFrame + lengthFrames), with lengthFrames < 0 meaning to end)
// as a RIFF/WAVE file at `target`. Leaves zero `.tmp-*` files on success or failure.
base::Result<void> writeSampleBufferWavAtomic(const std::filesystem::path& target, const dsp::SampleBuffer& buffer,
                                              WavBitDepth format = WavBitDepth::Pcm16, std::int64_t startFrame = 0,
                                              std::int64_t lengthFrames = -1);
} // namespace services::library
