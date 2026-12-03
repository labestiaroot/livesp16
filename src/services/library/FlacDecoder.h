// Clean-room, bounded RFC-9639 subset FLAC decoder (worker threads only, zero external dependencies).
#pragma once

#include "base/Result.h"
#include "services/library/AudioFile.h"

#include <atomic>
#include <cstdint>
#include <vector>

namespace services::library
{
struct FlacStreamMeta
{
    AudioFileInfo info {};
    int minBlockSize = 0;
    int maxBlockSize = 0;
};

struct FlacDecodeOutput
{
    std::int64_t decodedFrames = 0;
    bool truncated = false;
    bool clipped = false;
    std::uint64_t pcmHash = 0;
};

// Probes `"fLaC"` magic, STREAMINFO and bounded metadata blocks without reading audio frames.
base::Result<FlacStreamMeta> probeFlacMeta(ByteSource& source);
base::Result<AudioFileInfo> probeFlac(ByteSource& source);

// Decodes up to `maxFrames` frames from a probed FLAC source into pre-allocated planar Int16 (`out16`)
// or planar Float32 (`outF`) buffers (with `outChannels` == 1 or 2). If `meta.info.channels > 2`, mixes down
// using convertPcm parity (even-indexed channels -> L, odd-indexed channels -> R).
base::Result<FlacDecodeOutput> decodeFlac(ByteSource& source, const FlacStreamMeta& meta, std::int64_t maxFrames,
                                          std::int16_t* const* out16, float* const* outF, int outChannels,
                                          std::uint64_t hashSeed, const std::atomic<bool>* cancel = nullptr,
                                          std::atomic<float>* progress = nullptr, double progressScale = 1.0);

// Dynamic-length variant for streaming FLAC files whose STREAMINFO declared totalSamples == 0.
// Decodes up to `maxFramesLimit` (0 = unlimited) and `maxMemoryBytes` (0 = unlimited) into `out16` or `outF`.
base::Result<FlacDecodeOutput> decodeFlacDynamic(ByteSource& source, const FlacStreamMeta& meta,
                                                 std::int64_t maxFramesLimit, std::int64_t maxMemoryBytes,
                                                 int outChannels, bool wantInt16, std::vector<std::int16_t> out16[2],
                                                 std::vector<float> outF[2], std::uint64_t hashSeed,
                                                 const std::atomic<bool>* cancel = nullptr,
                                                 std::atomic<float>* progress = nullptr, double progressScale = 1.0);
} // namespace services::library
