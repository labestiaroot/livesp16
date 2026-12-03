// File → SampleBuffer at the engine rate (Decoder.h).
#include "services/library/Decoder.h"

#include "services/library/FlacDecoder.h"
#include "services/library/Hash.h"
#include "services/library/Resampler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <new>

namespace services::library
{
namespace
{
using base::Result;
constexpr std::size_t kChunkBytes = 256 * 1024;

struct HashSeed // the format the PCM bytes are read with, and the rate the buffer is made for
{
    std::uint32_t encoding, bigEndian, channels, pad;
    std::uint64_t sourceRateMilliHz, engineRateMilliHz, frames;
};

std::int64_t framesWanted(const AudioFileInfo& info, double maxSeconds) noexcept
{
    if (maxSeconds <= 0)
        return info.frames;
    return std::min(info.frames, static_cast<std::int64_t>(std::ceil(maxSeconds * info.sampleRate)));
}

bool sameRate(double a, double b) noexcept { return std::fabs(a - b) < 1e-6; }

bool useInt16Storage(const AudioFileInfo& info, bool resample) noexcept
{
    return ! resample && info.channels <= 2 &&
           (info.encoding == PcmEncoding::U8 || info.encoding == PcmEncoding::S8 || info.encoding == PcmEncoding::S16);
}


bool cancelled(const DecodeOptions& o) noexcept { return o.cancel != nullptr && o.cancel->load(std::memory_order_relaxed); }

void notesFor(DecodeReport& report, const AudioFileInfo& info, std::int64_t frames, double engineRate,
              std::size_t bytes)
{
    if (report.mixedDown)
        report.notes.push_back(std::to_string(info.channels) + " channels mixed down to stereo");
    char buf[160];
    if (report.resampled)
    {
        std::snprintf(buf, sizeof buf, "Resampled from %.0f Hz to %.0f Hz", info.sampleRate, engineRate);
        report.notes.push_back(buf);
    }
    if (report.truncated)
        report.notes.push_back("The file is shorter than its header says: the available audio was loaded");
    if (report.longSample)
    {
        std::snprintf(buf, sizeof buf, "Long sample (%.1f min): it uses %.0f MB of memory",
                      static_cast<double>(frames) / info.sampleRate / 60.0,
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
        report.notes.push_back(buf);
    }
}
} // namespace

std::size_t Decoder::decodedBytes(const AudioFileInfo& info, double engineRate, double maxSeconds) noexcept
{
    const std::int64_t frames = framesWanted(info, maxSeconds);
    const bool resample = ! sameRate(info.sampleRate, engineRate) && frames > 0;
    const double out = ! resample
                           ? static_cast<double>(frames)
                           : std::ceil(static_cast<double>(frames) * engineRate / info.sampleRate);
    const dsp::SampleStorage storage =
        useInt16Storage(info, resample) ? dsp::SampleStorage::Int16 : dsp::SampleStorage::Float32;
    return dsp::sampleBufferBytesFor(static_cast<std::int64_t>(out), std::min(info.channels, 2), storage);
}

Result<DecodedAudio> Decoder::decode(const std::filesystem::path& file, double engineRate, DecodeReport& report,
                                     const DecodeOptions& options)
{
    auto source = FileSource::open(file);
    if (! source)
        return source.error();
    auto result = decode(*source.value(), engineRate, report, options);
    source.value()->releaseCache();
    return result;
}

Result<DecodedAudio> Decoder::decode(ByteSource& stream, double engineRate, DecodeReport& report,
                                     const DecodeOptions& options)
{
    auto probed = probeAudio(stream);
    if (! probed)
        return probed.error();
    const AudioFileInfo info = probed.value();
    report.source = info;
    if (! (engineRate >= kMinEngineRate && engineRate <= kMaxEngineRate))
        return Result<DecodedAudio>::failure("Cannot load the sample", "engine rate out of range");

    if (info.container == AudioContainer::Flac && info.frames == 0 && info.dataBytes > 0)
    {
        auto flacMetaRes = probeFlacMeta(stream);
        if (! flacMetaRes)
            return flacMetaRes.error();
        const int srcChannels = info.channels;
        const int channels = std::min(srcChannels, 2);
        const bool resample = ! sameRate(info.sampleRate, engineRate);
        const dsp::SampleStorage storage =
            useInt16Storage(info, resample) ? dsp::SampleStorage::Int16 : dsp::SampleStorage::Float32;
        const std::int64_t maxLimitFrames =
            options.maxSeconds > 0 ? static_cast<std::int64_t>(std::ceil(options.maxSeconds * info.sampleRate)) : 0;

        std::vector<std::int16_t> dyn16[2];
        std::vector<float> dynF[2];
        auto flacRes = decodeFlacDynamic(stream, flacMetaRes.value(), maxLimitFrames, options.limitBytes, channels,
                                         storage == dsp::SampleStorage::Int16, dyn16, dynF, 0, options.cancel,
                                         options.progress, resample ? 0.5 : 1.0);
        if (! flacRes)
            return flacRes.error();

        const std::int64_t frames = flacRes.value().decodedFrames;
        std::optional<Resampler> rs;
        if (resample && frames > 0)
            rs.emplace(info.sampleRate, engineRate);
        const std::int64_t outFrames = rs ? rs->outputFrames(frames) : frames;
        const std::size_t bytes = dsp::sampleBufferBytesFor(outFrames, channels, storage);
        const std::size_t scratch = resample ? static_cast<std::size_t>(frames) * sizeof(float) * channels : 0;
        if (bytes == 0 || (options.limitBytes > 0 && bytes + scratch > static_cast<std::size_t>(options.limitBytes)))
            return Result<DecodedAudio>::failure(kNoMemory, std::to_string(bytes + scratch) + " bytes needed");

        report.source.frames = frames;
        report.partial = maxLimitFrames > 0 && frames >= maxLimitFrames;
        report.truncated = info.truncated || flacRes.value().truncated;
        report.mixedDown = srcChannels > 2;
        report.resampled = resample && frames > 0;
        report.longSample = static_cast<double>(frames) / info.sampleRate > kLongSampleSeconds;
        if (flacRes.value().clipped)
            report.notes.push_back("Some samples exceeded full scale and were clipped");

        SampleBufferPtr buffer(dsp::allocateSampleBuffer(outFrames, channels, engineRate, storage));
        if (buffer == nullptr)
            return Result<DecodedAudio>::failure(kNoMemory, "allocation failed");

        if (storage == dsp::SampleStorage::Int16)
        {
            for (int c = 0; c < channels; ++c)
                if (frames > 0)
                    std::memcpy(dsp::writableChannel16(buffer.get(), c), dyn16[c].data(),
                                static_cast<std::size_t>(frames) * sizeof(std::int16_t));
        }
        else if (rs)
        {
            for (int c = 0; c < channels; ++c)
            {
                if (cancelled(options))
                    return Result<DecodedAudio>::failure(kCancelled);
                rs->process(dynF[c].data(), frames, dsp::writableChannel(buffer.get(), c), outFrames);
                if (options.progress != nullptr)
                    options.progress->store(0.5f + 0.5f * static_cast<float>(c + 1) / static_cast<float>(channels),
                                            std::memory_order_relaxed);
            }
        }
        else
        {
            for (int c = 0; c < channels; ++c)
                if (frames > 0)
                    std::memcpy(dsp::writableChannel(buffer.get(), c), dynF[c].data(),
                                static_cast<std::size_t>(frames) * sizeof(float));
        }

        if (options.progress != nullptr)
            options.progress->store(1.0f, std::memory_order_relaxed);
        notesFor(report, report.source, frames, engineRate, bytes);

        const HashSeed seedFields {static_cast<std::uint32_t>(info.encoding),
                                   info.bigEndian ? 1u : 0u,
                                   static_cast<std::uint32_t>(srcChannels),
                                   0,
                                   static_cast<std::uint64_t>(std::llround(info.sampleRate * 1000)),
                                   static_cast<std::uint64_t>(std::llround(engineRate * 1000)),
                                   static_cast<std::uint64_t>(frames)};
        Xxh64 combinedHash(Xxh64::of(&seedFields, sizeof seedFields));
        const std::uint64_t pcmDigest = flacRes.value().pcmHash;
        combinedHash.update(&pcmDigest, sizeof pcmDigest);
        buffer->contentId = combinedHash.digest();

        DecodedAudio result;
        result.buffer = std::move(buffer);
        return result;
    }

    const std::int64_t frames = framesWanted(info, options.maxSeconds);
    const int srcChannels = info.channels;
    const int channels = std::min(srcChannels, 2);
    const bool resample = ! sameRate(info.sampleRate, engineRate) && frames > 0;
    const dsp::SampleStorage storage =
        useInt16Storage(info, resample) ? dsp::SampleStorage::Int16 : dsp::SampleStorage::Float32;
    // Bound before anything is built from the header's numbers (the resampler table is small; the buffers are not).
    const double estimate = static_cast<double>(decodedBytes(info, engineRate, options.maxSeconds)) +
                            (resample ? static_cast<double>(frames) * sizeof(float) * channels : 0.0);
    if (options.limitBytes > 0 && estimate > static_cast<double>(options.limitBytes))
        return Result<DecodedAudio>::failure(kNoMemory, std::to_string(static_cast<std::int64_t>(estimate)) +
                                                            " bytes needed");
    std::optional<Resampler> rs;
    if (resample)
        rs.emplace(info.sampleRate, engineRate);
    const std::int64_t outFrames = rs ? rs->outputFrames(frames) : frames;
    const std::size_t bytes = dsp::sampleBufferBytesFor(outFrames, channels, storage);
    const std::size_t scratch = resample ? static_cast<std::size_t>(frames) * sizeof(float) * channels : 0;
    if (bytes == 0 || (options.limitBytes > 0 && bytes + scratch > static_cast<std::size_t>(options.limitBytes)))
        return Result<DecodedAudio>::failure(kNoMemory, std::to_string(bytes + scratch) + " bytes needed");

    report.partial = frames < info.frames;
    report.truncated = info.truncated;
    report.mixedDown = srcChannels > 2;
    report.resampled = resample;
    report.longSample = static_cast<double>(frames) / info.sampleRate > kLongSampleSeconds;

    SampleBufferPtr buffer(dsp::allocateSampleBuffer(outFrames, channels, engineRate, storage));
    if (buffer == nullptr)
        return Result<DecodedAudio>::failure(kNoMemory, "allocation failed");

    std::vector<float> native[2];
    float* dst[2] = {nullptr, nullptr};
    std::int16_t* dst16[2] = {nullptr, nullptr};
    std::vector<unsigned char> chunk;
    const int frameBytes = info.bytesPerFrame;
    const std::int64_t chunkFrames =
        info.container == AudioContainer::Flac
            ? 0
            : std::max<std::int64_t>(1, static_cast<std::int64_t>(kChunkBytes) / std::max(1, frameBytes));
    try
    {
        for (int c = 0; c < channels; ++c)
        {
            if (storage == dsp::SampleStorage::Int16)
                dst16[c] = dsp::writableChannel16(buffer.get(), c);
            else if (resample)
            {
                native[c].assign(static_cast<std::size_t>(frames), 0.0f);
                dst[c] = native[c].data();
            }
            else
                dst[c] = dsp::writableChannel(buffer.get(), c);
        }
        if (chunkFrames > 0)
            chunk.resize(static_cast<std::size_t>(chunkFrames * frameBytes));
    }
    catch (const std::bad_alloc&)
    {
        return Result<DecodedAudio>::failure(kNoMemory, "scratch allocation failed");
    }

    const HashSeed seedFields {static_cast<std::uint32_t>(info.encoding),
                               info.bigEndian ? 1u : 0u,
                               static_cast<std::uint32_t>(srcChannels),
                               0,
                               static_cast<std::uint64_t>(std::llround(info.sampleRate * 1000)),
                               static_cast<std::uint64_t>(std::llround(engineRate * 1000)),
                               static_cast<std::uint64_t>(frames)};
    const std::uint64_t seedDigest = Xxh64::of(&seedFields, sizeof seedFields);
    std::uint64_t contentDigest = seedDigest;

    if (info.container == AudioContainer::Flac)
    {
        if (frames > 0)
        {
            auto flacMetaRes = probeFlacMeta(stream);
            if (! flacMetaRes)
                return flacMetaRes.error();
            auto flacRes = decodeFlac(stream, flacMetaRes.value(), frames,
                                      storage == dsp::SampleStorage::Int16 ? dst16 : nullptr,
                                      storage == dsp::SampleStorage::Float32 ? dst : nullptr, channels, seedDigest,
                                      options.cancel, options.progress, resample ? 0.5 : 1.0);
            if (! flacRes)
                return flacRes.error();
            if (flacRes.value().truncated)
                report.truncated = true;
            if (flacRes.value().clipped)
                report.notes.push_back("Some samples exceeded full scale and were clipped");
            contentDigest = flacRes.value().pcmHash;
        }
    }
    else
    {
        Xxh64 hash(seedDigest);
        std::int64_t done = 0, at = info.dataOffset;
        while (done < frames)
        {
            if (cancelled(options))
                return Result<DecodedAudio>::failure(kCancelled);
            const std::int64_t want = std::min(chunkFrames, frames - done);
            const std::size_t got = stream.read(at, chunk.data(), static_cast<std::size_t>(want * frameBytes));
            const auto gotFrames = static_cast<std::int64_t>(got) / frameBytes;
            if (gotFrames <= 0)
            {
                report.truncated = true; // the rest stays silent (the buffer is zero-filled)
                break;
            }
            at += gotFrames * frameBytes;
            hash.update(chunk.data(), static_cast<std::size_t>(gotFrames * frameBytes));
            if (storage == dsp::SampleStorage::Int16)
            {
                std::int16_t* out16[2] = {dst16[0] + done, channels > 1 ? dst16[1] + done : nullptr};
                convertPcm16(chunk.data(), info.encoding, info.bigEndian, srcChannels, gotFrames, out16, channels);
            }
            else
            {
                float* out[2] = {dst[0] + done, channels > 1 ? dst[1] + done : nullptr};
                convertPcm(chunk.data(), info.encoding, info.bigEndian, srcChannels, gotFrames, out, channels);
            }
            done += gotFrames;
            if (options.progress != nullptr)
                options.progress->store(static_cast<float>(static_cast<double>(done) / static_cast<double>(frames) *
                                                           (resample ? 0.5 : 1.0)),
                                        std::memory_order_relaxed);
        }
        contentDigest = hash.digest();
    }

    if (rs)
        for (int c = 0; c < channels; ++c)
        {
            if (cancelled(options))
                return Result<DecodedAudio>::failure(kCancelled);
            rs->process(native[c].data(), frames, dsp::writableChannel(buffer.get(), c), outFrames);
            if (options.progress != nullptr)
                options.progress->store(0.5f + 0.5f * static_cast<float>(c + 1) / static_cast<float>(channels),
                                        std::memory_order_relaxed);
        }
    if (options.progress != nullptr)
        options.progress->store(1.0f, std::memory_order_relaxed);
    notesFor(report, info, frames, engineRate, bytes);

    buffer->contentId = contentDigest;
    DecodedAudio result;
    const double scale = engineRate / info.sampleRate;
    if (info.loopStart && info.loopEnd && *info.loopEnd <= frames)
    {
        result.loopStart = std::llround(static_cast<double>(*info.loopStart) * scale);
        result.loopEnd = std::min<std::int64_t>(outFrames, std::llround(static_cast<double>(*info.loopEnd) * scale));
    }
    result.buffer = std::move(buffer);
    return result;
}
} // namespace services::library
