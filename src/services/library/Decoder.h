// Sample decoder (LIB-020/021/022), ported from v1 services/library/Decoder without JUCE: WAV/AIFF (AudioFile.h) →
// a dsp::SampleBuffer at the engine rate — mixed down to ≤ 2 channels, resampled (Resampler.h) when the file's rate
// differs, padded and 16-byte aligned (dsp/SampleBuffer.h), its contentId the XXH64 of the PCM bytes seeded with the
// format and both rates, computed while reading. Damaged or unsupported files are refused with a message, never a
// crash (fuzzed). Above 10 minutes the load proceeds with a warning; above DecodeOptions::limitBytes it is refused.
//
// Worker threads only (never the audio thread; the message thread only for tiny files in tests).
// Budget on one A9 core: 16-bit stereo 44.1 kHz ≥ 100× real time, resampling ≥ 15× real time (bench_decode).
#pragma once

#include "base/Result.h"
#include "dsp/SampleBuffer.h"
#include "services/library/AudioFile.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace services::library
{
// A buffer not yet published (refs = 0): freed on destruction unless released to the pool.
using SampleBufferPtr = std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter>;

struct DecodeOptions
{
    double maxSeconds = 0;                           // > 0: decode at most this much from the start (preview)
    std::int64_t limitBytes = 0;                     // > 0: refuse when the buffer (+ scratch) would be larger
    const std::atomic<bool>* cancel = nullptr;       // set → the decode stops with kCancelled
    std::atomic<float>* progress = nullptr;          // 0…1 while decoding
};

struct DecodeReport
{
    AudioFileInfo source {};
    std::vector<std::string> notes; // user-facing notes: mixdown, resampling, truncation, length warning
    bool mixedDown = false, resampled = false, truncated = false, longSample = false, partial = false;
};

struct DecodedAudio
{
    SampleBufferPtr buffer;                         // refs = 0; the pool publishes it
    std::optional<std::int64_t> loopStart, loopEnd; // the file's loop, in buffer (engine-rate) frames
};

class Decoder
{
public:
    static constexpr double kLongSampleSeconds = 600; // LIB-022 warning threshold
    static constexpr double kMinEngineRate = 8000, kMaxEngineRate = 384000;
    static constexpr const char* kCancelled = "Cancelled";
    static constexpr const char* kNoMemory = "Not enough memory for this sample";

    static base::Result<DecodedAudio> decode(const std::filesystem::path&, double engineRate, DecodeReport&,
                                             const DecodeOptions& = {});
    static base::Result<DecodedAudio> decode(ByteSource&, double engineRate, DecodeReport&, const DecodeOptions& = {});

    // Bytes the decoded buffer of `info` takes at `engineRate` (limit checks before decoding).
    static std::size_t decodedBytes(const AudioFileInfo& info, double engineRate, double maxSeconds = 0) noexcept;
};
} // namespace services::library
