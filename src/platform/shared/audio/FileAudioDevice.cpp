#include "platform/shared/audio/FileAudioDevice.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "base/threads/Spawn.h"
#include "platform/shared/audio/PcmFormat.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace platform::shared
{
hal::AudioDeviceInfo FileAudioDevice::describe(const std::string& path)
{
    hal::AudioDeviceInfo i;
    i.id = path.empty() ? "file" : "file:" + path;
    i.name = path.empty() ? "WAV file" : "WAV file " + path;
    i.kind = hal::AudioDeviceKind::File;
    for (double r : {44100.0, 48000.0, 88200.0, 96000.0})
        i.layouts.push_back({r, 0, 2, {hal::SampleFormat::S16, hal::SampleFormat::F32}});
    return i;
}

FileAudioDevice::FileAudioDevice(std::string path, hal::AudioFormat format, const base::threads::ThreadMap& map,
                                 WavSampleFormat sampleFormat, double ringSeconds)
    : PacedAudioDevice(describe(path), format, map), path_(std::move(path)), sampleFormat_(sampleFormat),
      ringSeconds_(ringSeconds), map_(map)
{
}

FileAudioDevice::~FileAudioDevice() { stop(); }

base::Result<void> FileAudioDevice::opened()
{
    const auto& f = format();
    const bool supportedSampleFormat =
        sampleFormat_ == WavSampleFormat::Pcm16 || sampleFormat_ == WavSampleFormat::Float32;
    if (f.outputChannels <= 0 || ! std::isfinite(f.rate) || f.rate <= 0.0 ||
        f.rate > static_cast<double>(std::numeric_limits<int>::max()) || f.periodFrames <= 0 ||
        ! std::isfinite(ringSeconds_) || ringSeconds_ <= 0.0 || ! supportedSampleFormat)
        return base::Result<void>::failure("Invalid audio format", path_);
    if (auto r = writer_.open(path_, static_cast<int>(f.rate), f.outputChannels, sampleFormat_); ! r)
        return r;
    ringFrames_ = std::max<std::size_t>(static_cast<std::size_t>(ringSeconds_ * f.rate),
                                        4 * static_cast<std::size_t>(f.periodFrames));
    ring_.assign(ringFrames_ * static_cast<std::size_t>(f.outputChannels), 0.0f);
    chunk_.assign(ring_.size(), 0.0f);
    pcm_.assign(ring_.size(), 0);
    head_.store(0, std::memory_order_relaxed);
    tail_.store(0, std::memory_order_relaxed);
    written_.store(0, std::memory_order_relaxed);
    writeFailed_.store(false, std::memory_order_relaxed);
    quitWriter_.store(false, std::memory_order_relaxed);
    auto t = base::threads::spawn(map_, base::threads::Role::Recorder, [this] { runWriter(); }, "audio-file");
    if (! t)
    {
        (void) writer_.close();
        return t.error();
    }
    writerThread_ = std::move(t.value());
    return {};
}

void FileAudioDevice::closed()
{
    quitWriter_.store(true, std::memory_order_release);
    writerThread_.join();
    drain();
    (void) writer_.close();
}

void FileAudioDevice::deliver(const PlanarBuffers& b) noexcept
{
    const auto frames = static_cast<std::uint64_t>(b.frames());
    const auto head = head_.load(std::memory_order_relaxed);
    if (head + frames - tail_.load(std::memory_order_acquire) > ringFrames_)
    {
        countXrun();
        return;
    }
    const int channels = b.outputCount();
    for (std::uint64_t i = 0; i < frames; ++i)
    {
        float* frame = ring_.data() + ((head + i) % ringFrames_) * static_cast<std::size_t>(channels);
        for (int c = 0; c < channels; ++c)
            frame[c] = b.output(c)[i];
    }
    head_.store(head + frames, std::memory_order_release);
}

std::size_t FileAudioDevice::drain()
{
    const auto channels = static_cast<std::size_t>(format().outputChannels);
    const auto tail = tail_.load(std::memory_order_relaxed);
    const auto head = head_.load(std::memory_order_acquire);
    const auto frames = static_cast<std::size_t>(head - tail);
    if (frames == 0)
        return 0;
    for (std::size_t i = 0; i < frames; ++i)
        std::copy_n(ring_.data() + ((tail + i) % ringFrames_) * channels, channels, chunk_.data() + i * channels);
    tail_.store(head, std::memory_order_release);
    if (writeFailed_.load(std::memory_order_relaxed))
        return 0;
    const auto samples = frames * channels;
    bool ok = false;
    if (sampleFormat_ == WavSampleFormat::Float32)
        ok = writer_.write(std::span<const float>(chunk_.data(), samples));
    else if (sampleFormat_ == WavSampleFormat::Pcm16)
    {
        for (std::size_t i = 0; i < samples; ++i)
            pcm_[i] = toS16(chunk_[i]);
        ok = writer_.write(std::span<const std::int16_t>(pcm_.data(), samples));
    }
    else
        ok = false;
    if (! ok)
    {
        if (! writeFailed_.exchange(true, std::memory_order_relaxed))
            APP_LOG_WARN("audio", "file device write failed: %s", path_.c_str());
        return 0;
    }
    written_.fetch_add(frames, std::memory_order_relaxed);
    return frames;
}

void FileAudioDevice::runWriter() noexcept
{
    while (! quitWriter_.load(std::memory_order_acquire))
        if (drain() == 0)
            base::os::sleepForNs(5'000'000);
}
} // namespace platform::shared
