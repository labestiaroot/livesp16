// Background disk streamer on Role::Stream (Core 2) feeding hybrid pre-roll + SPSC StreamRings (PR-04 C13b).
//
// Long native-rate 8/16-bit mono/stereo PCM files (>= kDefaultThresholdFrames) can stream directly from disk via
// FileSource::AccessHint::Sequential (O_NOATIME + POSIX_FADV_SEQUENTIAL + pread): openStream() synchronously fills
// the zero-latency RAM pre-roll [0 .. preRollFrames) and primes up to ringCapacity / 2 frames so playback starts
// immediately, then the dedicated Role::Stream thread continuously feeds the remaining frames and services seeks.
//
// Non-real-time control methods (openStream, closeStream, ~DiskStreamer) lock; the audio thread reads only through
// StreamSession::ring (lock-free, zero-alloc).
#pragma once

#include "base/Result.h"
#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"
#include "dsp/StreamRing.h"
#include "services/library/AudioFile.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <vector>

namespace services::library
{
struct StreamSession
{
    dsp::StreamRing ring;
    AudioFileInfo info {};
    std::unique_ptr<FileSource> source;
    std::int64_t nextFileFrame = 0; // owned by Role::Stream after registration
    std::atomic<bool> closed {false};

    ~StreamSession();
};

using StreamHandle = StreamSession;

class DiskStreamer
{
public:
    static constexpr std::int64_t kDefaultThresholdFrames = 44100LL * 60LL;

    explicit DiskStreamer(const base::threads::ThreadMap& map = {});
    ~DiskStreamer();
    DiskStreamer(const DiskStreamer&) = delete;
    DiskStreamer& operator= (const DiskStreamer&) = delete;

    static bool shouldStream(const AudioFileInfo& info, double engineRate,
                             std::int64_t thresholdFrames = kDefaultThresholdFrames) noexcept;

    base::Result<std::shared_ptr<StreamHandle>> openStream(
        const std::filesystem::path& file, double engineRate,
        int preRollFrames = dsp::StreamRing::kDefaultPreRollFrames,
        std::size_t ringFrames = dsp::StreamRing::kDefaultRingFrames);

    void closeStream(const std::shared_ptr<StreamHandle>& session);
    void notify() noexcept;

    std::uint64_t pretouchedPages() const noexcept { return pretouchedPages_.load(std::memory_order_relaxed); }
    std::uint64_t pretouchedBytes() const noexcept { return pretouchedBytes_.load(std::memory_order_relaxed); }

private:
    void loop();
    bool feedSession(StreamSession& session, std::vector<unsigned char>& rawBuf,
                     std::vector<std::int16_t>& tmpL, std::vector<std::int16_t>& tmpR);

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<std::shared_ptr<StreamHandle>> streams_;
    std::atomic<bool> notified_ {false};
    std::atomic<std::uint64_t> pretouchedPages_ {0};
    std::atomic<std::uint64_t> pretouchedBytes_ {0};
    bool stopping_ = false;
    base::os::Thread thread_;
};
} // namespace services::library
