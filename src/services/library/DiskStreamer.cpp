// Role::Stream background disk streamer implementation (DiskStreamer.h).
#include "services/library/DiskStreamer.h"

#include "base/Log.h"
#include "base/threads/Spawn.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace services::library
{
namespace
{
constexpr std::int64_t kReadChunkFrames = 4096;

bool readAndConvertChunk(StreamSession& s, std::int64_t fileFrame, std::int64_t count,
                         std::vector<unsigned char>& rawBuf, std::vector<std::int16_t>& tmpL,
                         std::vector<std::int16_t>& tmpR, std::int64_t& outFrames)
{
    outFrames = 0;
    if (count <= 0 || s.source == nullptr || s.info.bytesPerFrame <= 0)
        return false;
    const std::size_t needBytes = static_cast<std::size_t>(count) * static_cast<std::size_t>(s.info.bytesPerFrame);
    if (rawBuf.size() < needBytes)
        rawBuf.resize(needBytes);
    if (tmpL.size() < static_cast<std::size_t>(count))
        tmpL.resize(static_cast<std::size_t>(count));
    if (s.info.channels == 2 && tmpR.size() < static_cast<std::size_t>(count))
        tmpR.resize(static_cast<std::size_t>(count));

    const std::int64_t offset = s.info.dataOffset + fileFrame * s.info.bytesPerFrame;
    const std::size_t gotBytes = s.source->read(offset, rawBuf.data(), needBytes);
    outFrames = static_cast<std::int64_t>(gotBytes) / s.info.bytesPerFrame;
    if (outFrames <= 0)
        return false;

    std::int16_t* out[2] = {tmpL.data(), s.info.channels == 2 ? tmpR.data() : nullptr};
    convertPcm16(rawBuf.data(), s.info.encoding, s.info.bigEndian, s.info.channels, outFrames, out, s.info.channels);
    return true;
}
} // namespace

StreamSession::~StreamSession()
{
    if (source)
        source->releaseCache();
}

DiskStreamer::DiskStreamer(const base::threads::ThreadMap& map)
{
    auto t = base::threads::spawn(map, base::threads::Role::Stream, [this] { loop(); }, "stream");
    if (! t)
        APP_LOG_WARN("library", "stream thread: %s", t.error().message.c_str());
    else
        thread_ = std::move(t.value());
}

DiskStreamer::~DiskStreamer()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    thread_.join();

    std::vector<std::shared_ptr<StreamHandle>> remaining;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        remaining.swap(streams_);
    }
    for (auto& s : remaining)
    {
        if (s)
        {
            s->closed.store(true, std::memory_order_release);
            if (s->source)
                s->source->releaseCache();
        }
    }
}

bool DiskStreamer::shouldStream(const AudioFileInfo& info, double engineRate, std::int64_t thresholdFrames) noexcept
{
    if (info.container == AudioContainer::Flac)
        return false;
    if (info.frames <= 0 || info.frames < thresholdFrames)
        return false;
    if (info.channels < 1 || info.channels > 2)
        return false;
    if (info.encoding != PcmEncoding::U8 && info.encoding != PcmEncoding::S8 && info.encoding != PcmEncoding::S16)
        return false;
    return std::fabs(info.sampleRate - engineRate) < 1e-6;
}

base::Result<std::shared_ptr<StreamHandle>> DiskStreamer::openStream(const std::filesystem::path& file,
                                                                     double engineRate, int preRollFrames,
                                                                     std::size_t ringFrames)
{
    auto source = FileSource::open(file, FileSource::AccessHint::Sequential);
    if (! source)
        return source.error();
    auto probed = probeAudio(*source.value());
    if (! probed)
        return probed.error();
    const AudioFileInfo info = probed.value();
    if (info.container == AudioContainer::Flac || info.channels < 1 || info.channels > 2 ||
        (info.encoding != PcmEncoding::U8 && info.encoding != PcmEncoding::S8 && info.encoding != PcmEncoding::S16) ||
        std::fabs(info.sampleRate - engineRate) >= 1e-6 || info.frames < 0)
        return base::Error {"Cannot stream the sample", "unsupported format or sample rate"};

    auto session = std::make_shared<StreamHandle>();
    session->info = info;
    session->source = std::move(source.value());
    session->ring.prepare(info.frames, info.channels, engineRate, preRollFrames, ringFrames);

    std::vector<unsigned char> rawBuf;
    std::vector<std::int16_t> tmpL, tmpR;

    // 1. Synchronously fill pre-roll [0 .. preRollFrames) for zero-latency trigger start.
    const std::int64_t actualPreRoll = session->ring.preRollFrames();
    std::int64_t pos = 0;
    while (pos < actualPreRoll)
    {
        const std::int64_t want = std::min(kReadChunkFrames, actualPreRoll - pos);
        std::int64_t got = 0;
        if (! readAndConvertChunk(*session, pos, want, rawBuf, tmpL, tmpR, got))
        {
            pos = info.frames; // truncated file: remaining pre-roll and tail stay zero-filled
            break;
        }
        session->ring.writePreRoll(tmpL.data(), info.channels == 2 ? tmpR.data() : nullptr, static_cast<int>(got));
        pos += got;
    }

    // 2. Prime initial ring up to ringCapacity / 2 synchronously before handing off to Role::Stream.
    const std::int64_t primeEnd = std::min<std::int64_t>(
        info.frames, pos + static_cast<std::int64_t>(session->ring.ringCapacity() / 2));
    while (pos < primeEnd && session->ring.writableFrames() > 0)
    {
        const std::int64_t want = std::min<std::int64_t>({kReadChunkFrames, primeEnd - pos,
                                                          static_cast<std::int64_t>(session->ring.writableFrames())});
        std::int64_t got = 0;
        if (! readAndConvertChunk(*session, pos, want, rawBuf, tmpL, tmpR, got))
        {
            pos = info.frames;
            break;
        }
        const std::size_t wrote =
            session->ring.writeChunk(tmpL.data(), info.channels == 2 ? tmpR.data() : nullptr,
                                     static_cast<std::size_t>(got));
        pos += static_cast<std::int64_t>(wrote);
        if (wrote < static_cast<std::size_t>(got))
            break;
    }
    session->nextFileFrame = pos;

    // Pre-touch all pre-roll and ring pages on this non-RT thread before publishing to RT audio (ERR-12 safe).
    std::size_t touchedBytes = 0;
    const std::size_t touchedPages = session->ring.pretouch(&touchedBytes);
    if (touchedPages > 0)
    {
        pretouchedPages_.fetch_add(touchedPages, std::memory_order_relaxed);
        pretouchedBytes_.fetch_add(touchedBytes, std::memory_order_relaxed);
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (! stopping_)
            streams_.push_back(session);
    }
    wake_.notify_all();
    return session;
}

void DiskStreamer::closeStream(const std::shared_ptr<StreamHandle>& session)
{
    if (! session)
        return;
    session->closed.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::erase(streams_, session);
    }
    wake_.notify_all();
}

void DiskStreamer::notify() noexcept
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        notified_.store(true, std::memory_order_release);
    }
    wake_.notify_all();
}

bool DiskStreamer::feedSession(StreamSession& s, std::vector<unsigned char>& rawBuf,
                               std::vector<std::int16_t>& tmpL, std::vector<std::int16_t>& tmpR)
{
    if (s.closed.load(std::memory_order_acquire))
        return false;

    bool didWork = false;
    std::int64_t seekTarget = 0;
    std::uint64_t seekGen = 0;
    if (s.ring.pollSeek(seekTarget, seekGen))
    {
        const std::int64_t ringStart =
            std::clamp<std::int64_t>(seekTarget, s.ring.preRollFrames(), s.info.frames);
        s.ring.resetAfterSeek(ringStart, seekGen);
        s.nextFileFrame = ringStart;
        didWork = true;
    }

    while (! s.closed.load(std::memory_order_acquire) && s.nextFileFrame < s.info.frames &&
           s.ring.writableFrames() > 0)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_)
                return didWork;
        }
        if (s.ring.pollSeek(seekTarget, seekGen))
        {
            const std::int64_t ringStart =
                std::clamp<std::int64_t>(seekTarget, s.ring.preRollFrames(), s.info.frames);
            s.ring.resetAfterSeek(ringStart, seekGen);
            s.nextFileFrame = ringStart;
            didWork = true;
        }
        const std::size_t writable = s.ring.writableFrames();
        if (writable == 0 || s.nextFileFrame >= s.info.frames)
            break;
        const std::int64_t want = std::min<std::int64_t>(
            {kReadChunkFrames, s.info.frames - s.nextFileFrame, static_cast<std::int64_t>(writable)});
        std::int64_t got = 0;
        if (! readAndConvertChunk(s, s.nextFileFrame, want, rawBuf, tmpL, tmpR, got))
        {
            s.nextFileFrame = s.info.frames;
            break;
        }
        const std::size_t wrote =
            s.ring.writeChunk(tmpL.data(), s.info.channels == 2 ? tmpR.data() : nullptr,
                              static_cast<std::size_t>(got));
        s.nextFileFrame += static_cast<std::int64_t>(wrote);
        didWork = true;
        if (wrote < static_cast<std::size_t>(got))
            break;
    }
    return didWork;
}

void DiskStreamer::loop()
{
    std::vector<unsigned char> rawBuf;
    std::vector<std::int16_t> tmpL, tmpR;
    std::vector<std::shared_ptr<StreamHandle>> snapshot;

    for (;;)
    {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (stopping_)
                return;
            snapshot = streams_;
        }

        bool didWork = false;
        for (const auto& s : snapshot)
        {
            if (s && feedSession(*s, rawBuf, tmpL, tmpR))
                didWork = true;
        }
        snapshot.clear();

        if (didWork)
            continue;

        std::unique_lock<std::mutex> lock(mutex_);
        if (stopping_)
            return;
        if (notified_.exchange(false, std::memory_order_acq_rel))
            continue;
        wake_.wait_for(lock, std::chrono::milliseconds(10),
                       [this] { return stopping_ || notified_.load(std::memory_order_acquire); });
        notified_.store(false, std::memory_order_release);
    }
}
} // namespace services::library
