// The unit's internal audio device (see CodecGroup.h).
#include "platform/imx6/audio/CodecGroup.h"

#include "base/Limits.h"
#include "base/Log.h"
#include "base/os/Fpu.h"
#include "base/os/Memory.h"
#include "base/os/Time.h"
#include "base/simd/F32x4.h"
#include "base/threads/Spawn.h"
#include "platform/imx6/audio/AnalogLoop.h"
#include "platform/imx6/io/CodecMap.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace platform::imx6
{
struct CodecGroup::Pcm
{
    snd_pcm_t* pcm = nullptr;
    unsigned channels = 0;
    unsigned sampleBits = 0;
    bool mmap = false;
    bool blocking = false;
    ~Pcm()
    {
        if (pcm != nullptr)
        {
            snd_pcm_drop(pcm);
            snd_pcm_close(pcm);
            pcm = nullptr;
        }
    }
};

namespace
{
constexpr std::size_t kFallbackChunkFrames = 64u;

std::string alsaError(const std::string& pcm, const char* what, int err)
{
    return pcm + ": " + what + ": " + snd_strerror(err);
}

template <typename Sample>
bool validateMmapAreas(const snd_pcm_channel_area_t* areas, unsigned channels, unsigned sampleBits,
                       snd_pcm_uframes_t offset, Sample*& outPtr) noexcept
{
    if (areas == nullptr || channels == 0u || channels > static_cast<unsigned>(boards::kMainPcmChannels))
        return false;
    std::array<io::DmaChannelArea, boards::kMainPcmChannels> dmaAreas {};
    for (unsigned c = 0u; c < channels; ++c)
        dmaAreas[c] = {areas[c].addr, areas[c].first, areas[c].step};
    if (! io::isContiguousInterleavedArea(std::span<const io::DmaChannelArea>(dmaAreas.data(), channels), channels,
                                          sampleBits))
        return false;
    auto* raw = io::interleavedRingFrame(areas[0].addr, areas[0].first, areas[0].step,
                                         static_cast<std::size_t>(offset));
    if ((reinterpret_cast<std::uintptr_t>(raw) % alignof(Sample)) != 0u)
        return false;
    outPtr = static_cast<Sample*>(raw);
    return true;
}

void ensurePlaybackStarted(snd_pcm_t* pcm) noexcept
{
    if (pcm != nullptr && snd_pcm_state(pcm) == SND_PCM_STATE_PREPARED)
        (void) snd_pcm_start(pcm);
}

template <typename Sample>
int beginMmapChunk(const CodecGroup::Pcm& p, std::size_t remaining, std::size_t& outOffset, std::size_t& outChunkFrames,
                   Sample*& outRingPtr, bool& outNonContiguous, const std::atomic<bool>* quit = nullptr) noexcept
{
    snd_pcm_sframes_t avail = snd_pcm_avail_update(p.pcm);
    if (avail < 0)
        return static_cast<int>(avail);
    while (avail == 0)
    {
        if (! p.blocking)
            return -EAGAIN;
        if (quit != nullptr && quit->load(std::memory_order_acquire))
            return -ECANCELED;
        if (snd_pcm_state(p.pcm) == SND_PCM_STATE_PREPARED)
            (void) snd_pcm_start(p.pcm);
        const int waitErr = snd_pcm_wait(p.pcm, 50);
        if (waitErr < 0)
        {
            if (waitErr == -EINTR)
                continue;
            return waitErr;
        }
        avail = snd_pcm_avail_update(p.pcm);
        if (avail < 0)
            return static_cast<int>(avail);
    }
    const snd_pcm_channel_area_t* areas = nullptr;
    snd_pcm_uframes_t offset = 0;
    snd_pcm_uframes_t frames = static_cast<snd_pcm_uframes_t>(remaining);
    if (const int err = snd_pcm_mmap_begin(p.pcm, &areas, &offset, &frames); err < 0)
        return err;
    if (frames == 0)
        return -EAGAIN;
    if (! validateMmapAreas<Sample>(areas, p.channels, p.sampleBits, offset, outRingPtr))
    {
        (void) snd_pcm_mmap_commit(p.pcm, offset, 0);
        outNonContiguous = true;
        return -EINVAL;
    }
    outOffset = static_cast<std::size_t>(offset);
    outChunkFrames = static_cast<std::size_t>(frames);
    return 0;
}

snd_pcm_sframes_t commitMmapChunk(snd_pcm_t* pcm, std::size_t offset, std::size_t frames) noexcept
{
    return snd_pcm_mmap_commit(pcm, static_cast<snd_pcm_uframes_t>(offset), static_cast<snd_pcm_uframes_t>(frames));
}

bool isPairSilent(const float* l, const float* r, int frames, float threshold) noexcept
{
    return base::simd::isPairSilentBelow(l, r, frames, threshold);
}

bool isLogicalSilent(std::span<const float* const> logical, int frames) noexcept
{
    for (const float* ch : logical)
        if (! base::simd::isBlockSilentBelow(ch, frames, base::kIdleSleepThreshold))
            return false;
    return true;
}

// One stream at 44.1 kHz, `channels` × `format`, the request's period; non-blocking unless `blocking`.
base::Result<std::unique_ptr<CodecGroup::Pcm>> openPcm(const std::string& name, snd_pcm_stream_t stream,
                                                       snd_pcm_format_t format, unsigned channels, unsigned rate,
                                                       snd_pcm_uframes_t period, unsigned periods, bool blocking,
                                                       bool tryMmap)
{
    using R = base::Result<std::unique_ptr<CodecGroup::Pcm>>;
    auto p = std::make_unique<CodecGroup::Pcm>();
    p->channels = channels;
    p->sampleBits = static_cast<unsigned>(snd_pcm_format_physical_width(format));
    p->blocking = blocking;
    if (int e = snd_pcm_open(&p->pcm, name.c_str(), stream, blocking ? 0 : SND_PCM_NONBLOCK); e < 0)
    {
        p->pcm = nullptr;
        return R::failure("The internal audio device is not available", alsaError(name, "open", e));
    }
    snd_pcm_hw_params_t* hw = nullptr;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_uframes_t buffer = period * periods;
    int e = snd_pcm_hw_params_any(p->pcm, hw);
    if (e >= 0)
    {
        if (tryMmap && snd_pcm_hw_params_set_access(p->pcm, hw, SND_PCM_ACCESS_MMAP_INTERLEAVED) >= 0)
            p->mmap = true;
        else
        {
            if (tryMmap)
                e = snd_pcm_hw_params_any(p->pcm, hw);
            if (e >= 0)
                e = snd_pcm_hw_params_set_access(p->pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
            p->mmap = false;
        }
    }
    if (e >= 0)
        e = snd_pcm_hw_params_set_format(p->pcm, hw, format);
    if (e >= 0)
        e = snd_pcm_hw_params_set_channels(p->pcm, hw, channels);
    if (e >= 0)
        e = snd_pcm_hw_params_set_rate(p->pcm, hw, rate, 0);
    if (e >= 0)
        e = snd_pcm_hw_params_set_period_size(p->pcm, hw, period, 0);
    if (e >= 0)
        e = snd_pcm_hw_params_set_buffer_size_near(p->pcm, hw, &buffer);
    if (e >= 0)
        e = snd_pcm_hw_params(p->pcm, hw);
    if (e < 0)
        return R::failure("The internal audio device refuses the format", alsaError(name, "hw_params", e));
    snd_pcm_sw_params_t* sw = nullptr;
    snd_pcm_sw_params_alloca(&sw);
    int s = snd_pcm_sw_params_current(p->pcm, sw);
    if (s >= 0 && stream == SND_PCM_STREAM_PLAYBACK)
    {
        // Explicit start_threshold = boundary (matching DriftOS): streams stay PREPARED during prefill
        // and are started deterministically via snd_pcm_start() from the RT audio thread.
        // Do NOT set silence_threshold=0 / silence_size=boundary (destructive on Linux 3.0.101 ALSA).
        snd_pcm_uframes_t actualBuffer = buffer;
        (void) snd_pcm_hw_params_get_buffer_size(hw, &actualBuffer);
        snd_pcm_uframes_t boundary = 0;
        s = snd_pcm_sw_params_get_boundary(sw, &boundary);
        if (s >= 0)
            s = snd_pcm_sw_params_set_start_threshold(p->pcm, sw, boundary);
        if (s >= 0)
            s = snd_pcm_sw_params_set_stop_threshold(p->pcm, sw, actualBuffer);
    }
    else if (s >= 0)
    {
        s = snd_pcm_sw_params_set_start_threshold(p->pcm, sw, 1);
    }
    if (s >= 0)
        s = snd_pcm_sw_params_set_avail_min(p->pcm, sw, period);
    if (s >= 0)
        s = snd_pcm_sw_params(p->pcm, sw);
    if (s < 0)
        return R::failure("The internal audio device refuses the start settings", alsaError(name, "sw_params", s));
    return p;
}

const char* const kOutputNames[] = {"MAIN L", "MAIN R",   "OUT 3",         "OUT 4",        "OUT 5", "OUT 6",
                                    "OUT 7",  "OUT 8",    "PHONES L",      "PHONES R",     "FILTER SEND L",
                                    "FILTER SEND R"};
const char* const kInputNames[] = {"LINE IN L", "LINE IN R", "FILTER RETURN L", "FILTER RETURN R"};

// Whether a request for `asked` channels (−1 = all) reaches past the first `upTo`.
bool wants(int asked, int upTo) noexcept { return asked < 0 || asked > upTo; }
} // namespace

CodecGroup::CodecGroup(hal::AudioDeviceInfo info, const CodecOptions& options, const base::threads::ThreadMap& map)
    : info_(std::move(info)), options_(options), map_(map)
{
}

CodecGroup::~CodecGroup()
{
    stop();
    for (const io::PcmCloseSlot slot : io::kSlaveFirstCloseOrder)
        pcmSlot(slot).reset();
}

base::Result<std::unique_ptr<CodecGroup>> CodecGroup::open(hal::AudioDeviceInfo info, const hal::AudioRequest& request,
                                                           const CodecOptions& options,
                                                           const base::threads::ThreadMap& map)
{
    using R = base::Result<std::unique_ptr<CodecGroup>>;
    if (std::abs(request.rate - 44100.0) > 0.5)
        return R::failure("The internal audio device runs at 44.1 kHz only", std::to_string(request.rate));
    std::unique_ptr<CodecGroup> d(new CodecGroup(std::move(info), options, map));
    const auto period = static_cast<snd_pcm_uframes_t>(std::clamp(request.periodFrames, 32, 2048));
    const auto periods = static_cast<unsigned>(std::clamp(request.periods, 2, 8));
    // MAIN (16ch S16_LE TDM on imx-ssi.0 / Linux 3.0.101) always opens with RW_INTERLEAVED (matching DriftOS
    // and sp16-app): MMAP_INTERLEAVED on hw:ak4458audio,0 goes silent on physical SP-16 hardware, whereas RW
    // transfers 4 KiB/period (<0.07% CPU) with zero silence risk. PHONES/SEND/CAPTURE on ak4452 keep options.mmap.
    auto main = openPcm(options.mainPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S16_LE, boards::kMainPcmChannels,
                        44100, period, periods, true, false);
    if (! main)
        return main.error();
    d->main_ = std::move(main.value());
    d->format_ = {44100.0, static_cast<int>(period), static_cast<int>(periods), 0, 2 * io::kTdmPairs,
                  hal::SampleFormat::S16};
    for (int c = 0; c < 2 * io::kTdmPairs; ++c)
        d->outputNames_.push_back({kOutputNames[c]});
    if (! options.phonesPcm.empty() && wants(request.outputChannels, io::kPhonesFirst))
    {
        if (auto p = openPcm(options.phonesPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false, options.mmap))
        {
            d->phones_ = std::move(p.value());
            d->format_.outputChannels += 2;
            d->outputNames_.push_back({kOutputNames[io::kPhonesFirst]});
            d->outputNames_.push_back({kOutputNames[io::kPhonesFirst + 1]});
        }
        else
            d->note_ += "PHONES unavailable (" + p.error().detail + "); ";
    }
    if (! options.lineInPcm.empty() && wants(request.inputChannels, 0))
    {
        if (auto c = openPcm(options.lineInPcm, SND_PCM_STREAM_CAPTURE, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false, options.mmap))
        {
            d->lineIn_ = std::move(c.value());
            d->format_.inputChannels = 2;
            d->inputNames_.push_back({kInputNames[0]});
            d->inputNames_.push_back({kInputNames[1]});
        }
        else
            d->note_ += "LINE IN unavailable (" + c.error().detail + "); ";
    }
    // The filter loop opens independently of PHONES / LINE IN.
    if (! options.loopPcm.empty() && wants(request.outputChannels, io::kSendFirst))
    {
        if (auto p = openPcm(options.loopPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false, options.mmap))
        {
            d->send_ = std::move(p.value());
            d->sendOutIdx_ = d->format_.outputChannels;
            d->format_.outputChannels += 2;
            d->outputNames_.push_back({kOutputNames[io::kSendFirst]});
            d->outputNames_.push_back({kOutputNames[io::kSendFirst + 1]});
        }
        else
            d->note_ += "FILTER SEND unavailable (" + p.error().detail + "); ";
    }
    if (! options.loopPcm.empty() && wants(request.inputChannels, 2))
    {
        if (auto c = openPcm(options.loopPcm, SND_PCM_STREAM_CAPTURE, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false, options.mmap))
        {
            d->return_ = std::move(c.value());
            d->returnInIdx_ = d->format_.inputChannels;
            d->format_.inputChannels += 2;
            d->inputNames_.push_back({kInputNames[2]});
            d->inputNames_.push_back({kInputNames[3]});
        }
        else
            d->note_ += "FILTER RETURN unavailable (" + c.error().detail + "); ";
    }
    if (! d->main_->mmap)
        d->tdm_.assign(period * boards::kMainPcmChannels, 0);
    if (d->phones_ && ! d->phones_->mmap)
        d->phonesBytes_.assign(period * 2, 0);
    if (d->lineIn_ && ! d->lineIn_->mmap)
        d->lineBytes_.assign(period * 2, 0);
    if (d->send_ && ! d->send_->mmap)
        d->sendBytes_.assign(period * 2, 0);
    if (d->return_ && ! d->return_->mmap)
        d->returnBytes_.assign(period * 2, 0);
    d->buffers_.allocate(d->format_.inputChannels, d->format_.outputChannels, static_cast<int>(period));
    return d;
}

hal::AnalogLoop* CodecGroup::analogLoop() noexcept { return options_.loop; }

std::string CodecGroup::describe() const
{
    return options_.mainPcm + " TDM16 S16 (MAIN " + std::to_string(options_.map[0].left) + "/" +
           std::to_string(options_.map[0].right) + ")" + (phones_ ? ", PHONES " + options_.phonesPcm : "") +
           (lineIn_ ? ", LINE IN " + options_.lineInPcm : "") +
           (send_ ? ", FILTER SEND" : "") + (return_ ? ", FILTER RETURN " + options_.loopPcm : "") +
           (note_.empty() ? "" : "; " + note_) + (main_ && main_->mmap ? " [mmap]" : " [rw]");
}

base::Result<void> CodecGroup::start(hal::AudioCallback& callback)
{
    if (thread_.joinable())
        return {};
    callback_ = &callback;
    callback.prepare(format_);
    quit_.store(false, std::memory_order_release);
    lost_.store(false, std::memory_order_release);
    mainWasSilent_ = false;
    phonesWasSilent_ = false;
    sendWasSilent_ = false;
    allOutputsSilent_ = false;
    mainDither_ = {};
    phonesOut_.reset(); // the delay line starts from silence before the RT thread spawns
    lastCap_.fill(0.0f);
    auto pinArena = [](void* ptr, std::size_t bytes) noexcept {
        if (ptr == nullptr || bytes == 0)
            return;
        base::os::prefault(ptr, bytes);
        (void) base::os::lockMemory(ptr, bytes);
    };
    pinArena(tdm_.data(), tdm_.size() * sizeof(std::int16_t));
    pinArena(phonesBytes_.data(), phonesBytes_.size() * sizeof(std::int32_t));
    pinArena(lineBytes_.data(), lineBytes_.size() * sizeof(std::int32_t));
    pinArena(sendBytes_.data(), sendBytes_.size() * sizeof(std::int32_t));
    pinArena(returnBytes_.data(), returnBytes_.size() * sizeof(std::int32_t));
    if (format_.periodFrames > 0)
    {
        const std::size_t channelBytes = static_cast<std::size_t>(format_.periodFrames) * sizeof(float);
        for (int c = 0; c < buffers_.inputCount(); ++c)
            pinArena(buffers_.input(c), channelBytes);
        for (int c = 0; c < buffers_.outputCount(); ++c)
            pinArena(const_cast<float*>(buffers_.output(c)), channelBytes);
    }
    auto t = base::threads::spawn(map_, base::threads::Role::Audio, [this] { run(); }, "audio");
    if (! t)
        return base::Result<void>::failure("The audio thread cannot start", t.error().detail);
    thread_ = std::move(t.value());
    return {};
}

std::unique_ptr<CodecGroup::Pcm>& CodecGroup::pcmSlot(io::PcmCloseSlot slot) noexcept
{
    switch (slot)
    {
    case io::PcmCloseSlot::Return: return return_;
    case io::PcmCloseSlot::Send: return send_;
    case io::PcmCloseSlot::LineIn: return lineIn_;
    case io::PcmCloseSlot::Phones: return phones_;
    case io::PcmCloseSlot::Main: return main_;
    }
    return main_;
}

void CodecGroup::stop()
{
    quit_.store(true, std::memory_order_release);
    if (thread_.joinable())
        thread_.join();
    for (const io::PcmCloseSlot slot : io::kSlaveFirstCloseOrder)
        if (auto& p = pcmSlot(slot); p != nullptr && p->pcm != nullptr)
            snd_pcm_drop(p->pcm);
}

void CodecGroup::prefillStream(Pcm& p, const void* rwSilence) noexcept
{
    const auto period = static_cast<std::size_t>(format_.periodFrames);
    const std::size_t frameBytes = static_cast<std::size_t>(p.channels) * (p.sampleBits / 8u);
    if (! p.mmap)
    {
        if (rwSilence == nullptr || frameBytes == 0u)
            return;
        const auto* base = static_cast<const std::uint8_t*>(rwSilence);
        std::size_t done = 0;
        while (done < period)
        {
            const auto n = snd_pcm_writei(p.pcm, base + done * frameBytes,
                                          static_cast<snd_pcm_uframes_t>(period - done));
            if (n > 0)
            {
                done += static_cast<std::size_t>(n);
                continue;
            }
            if (n == -EINTR)
                continue;
            break;
        }
        return;
    }
    bool nonContiguous = false;
    const auto res = io::runDirectDmaChunks(
        period,
        [&](std::size_t /*done*/, std::size_t remaining, std::size_t& offset, std::size_t& chunkFrames) noexcept -> int {
            std::uint8_t* ringPtr = nullptr;
            const int err = beginMmapChunk<std::uint8_t>(p, remaining, offset, chunkFrames, ringPtr, nonContiguous);
            if (err < 0)
                return err;
            std::memset(ringPtr, 0, chunkFrames * frameBytes);
            return 0;
        },
        [&](std::size_t offset, std::size_t chunkFrames) noexcept {
            return commitMmapChunk(p.pcm, offset, chunkFrames);
        },
        [](int) noexcept -> bool { return false; });
    if (! res.ok && nonContiguous)
    {
        std::array<std::uint8_t, kFallbackChunkFrames * boards::kMainPcmChannels * sizeof(std::int16_t)> zeros {};
        std::size_t done = res.transferred;
        while (done < period)
        {
            const std::size_t chunk = std::min(kFallbackChunkFrames, period - done);
            const auto n = snd_pcm_mmap_writei(p.pcm, zeros.data(), static_cast<snd_pcm_uframes_t>(chunk));
            if (n <= 0)
                break;
            done += static_cast<std::size_t>(n);
        }
    }
}

void CodecGroup::prefill() noexcept
{
    // Prefill periods - 1 silence periods (2 periods = 11.6 ms at periods == 3) ahead of the first computed one,
    // then explicitly start all playback streams (start_threshold = boundary prevents auto-start during prefill).
    std::fill(tdm_.begin(), tdm_.end(), std::int16_t {0});
    std::fill(phonesBytes_.begin(), phonesBytes_.end(), 0);
    std::fill(sendBytes_.begin(), sendBytes_.end(), 0);
    phonesOut_.reset(); // the prefill's silence and the delay line agree: phones lag from a clean zero state
    const int count = std::max(1, format_.periods - 1);
    for (int i = 0; i < count; ++i)
    {
        prefillStream(*main_, tdm_.data());
        if (phones_)
            prefillStream(*phones_, phonesBytes_.data());
        if (send_)
            prefillStream(*send_, sendBytes_.data());
    }
    if (main_)
        ensurePlaybackStarted(main_->pcm);
    if (phones_)
        ensurePlaybackStarted(phones_->pcm);
    if (send_)
        ensurePlaybackStarted(send_->pcm);
}

bool CodecGroup::writeMain(std::span<const float* const> logical, bool silent) noexcept
{
    const auto period = static_cast<std::size_t>(format_.periodFrames);
    bool recovered = false;
    bool recoverFailed = false;
    auto recoverMain = [this, &recovered, &recoverFailed](int err) noexcept -> bool {
        // Bound recovery to at most 1 attempt per writeMain() call to prevent tight xrun spin-loops
        // pinning Core 1 when consecutive -EPIPE / -ESTRPIPE errors happen within a single period.
        if (recovered)
            return false;
        recovered = true;
        xruns_.fetch_add(1, std::memory_order_relaxed);
        if (err == -io::kDmaErrStrpipe)
        {
            const int resumeErr = snd_pcm_resume(main_->pcm);
            if (resumeErr == 0)
                return true;
            if (snd_pcm_recover(main_->pcm, err, 1) < 0)
            {
                APP_RTLOG_ERROR("audio", "main PCM resume/recover failed (err=%d, resume=%d)", err, resumeErr);
                recoverFailed = true;
                return false;
            }
        }
        else if (snd_pcm_recover(main_->pcm, err, 1) < 0)
        {
            APP_RTLOG_ERROR("audio", "main PCM recover failed (err=%d)", err);
            recoverFailed = true;
            return false;
        }
        if (snd_pcm_state(main_->pcm) != SND_PCM_STATE_PREPARED && snd_pcm_prepare(main_->pcm) < 0)
        {
            APP_RTLOG_ERROR("audio", "main PCM prepare failed after recover (err=%d)", err);
            recoverFailed = true;
            return false;
        }
        if (phones_)
            (void) snd_pcm_prepare(phones_->pcm);
        if (send_)
            (void) snd_pcm_prepare(send_->pcm);
        prefill();
        return true;
    };

    if (main_->mmap)
    {
        bool nonContiguous = false;
        const auto res = io::runDirectDmaChunks(
            period,
            [&](std::size_t done, std::size_t remaining, std::size_t& offset,
                std::size_t& chunkFrames) noexcept -> int {
                std::int16_t* ringPtr = nullptr;
                const int err = beginMmapChunk<std::int16_t>(*main_, remaining, offset, chunkFrames, ringPtr,
                                                             nonContiguous, &quit_);
                if (err < 0)
                    return err;
                if (silent)
                    std::memset(ringPtr, 0, chunkFrames * boards::kMainPcmChannels * sizeof(std::int16_t));
                else
                {
                    std::array<const float*, 2 * io::kTdmPairs> chunkLogical {};
                    for (std::size_t c = 0; c < chunkLogical.size() && c < logical.size(); ++c)
                        chunkLogical[c] = logical[c] != nullptr ? logical[c] + done : nullptr;
                    // −mainGain: the AK4458 DAC inverts phase; the negated gain restores stock polarity (SSOT-10).
                    // softClip: the C1 DAC soft clipper — the Mixer stays 100% linear (MasterLimiter off); the
                    // −6.02 dB mainGain puts hard-clip at float master > 2.0f, so only overshoot past the 0.95f
                    // DAC knee (float 1.90f) folds, transparently.
                    io::packTdm(chunkLogical, static_cast<int>(chunkFrames), options_.map, -options_.mainGain, ringPtr,
                                &mainDither_, /*softClip=*/true);
                }
                return 0;
            },
            [this](std::size_t offset, std::size_t chunkFrames) noexcept {
                return commitMmapChunk(main_->pcm, offset, chunkFrames);
            },
            recoverMain);
        if (res.ok)
        {
            ensurePlaybackStarted(main_->pcm);
            return true;
        }
        if (recovered && ! recoverFailed && io::isRecoverableDmaError(res.error))
            return true; // already recovered once this period; let next period pace cleanly
        if (! nonContiguous)
            return false;
        std::array<std::int16_t, kFallbackChunkFrames * boards::kMainPcmChannels> stackTdm {};
        std::size_t done = res.transferred;
        while (done < period)
        {
            const std::size_t chunk = std::min(kFallbackChunkFrames, period - done);
            if (! silent)
            {
                std::array<const float*, 2 * io::kTdmPairs> chunkLogical {};
                for (std::size_t c = 0; c < chunkLogical.size() && c < logical.size(); ++c)
                    chunkLogical[c] = logical[c] != nullptr ? logical[c] + done : nullptr;
                io::packTdm(chunkLogical, static_cast<int>(chunk), options_.map, -options_.mainGain, stackTdm.data(),
                            &mainDither_, /*softClip=*/true);
            }
            std::size_t written = 0;
            while (written < chunk)
            {
                const auto n = snd_pcm_mmap_writei(main_->pcm, stackTdm.data() + written * boards::kMainPcmChannels,
                                                   static_cast<snd_pcm_uframes_t>(chunk - written));
                if (n > 0)
                {
                    written += static_cast<std::size_t>(n);
                    continue;
                }
                if (n == 0)
                    return true;
                if (n == -EINTR)
                    continue;
                if (io::isRecoverableDmaError(static_cast<int>(n)))
                {
                    if (recovered)
                        return true; // bounded to 1 recovery/period; let next period pace cleanly
                    if (recoverMain(static_cast<int>(n)))
                        continue;
                    return false;
                }
                return false;
            }
            done += chunk;
        }
        ensurePlaybackStarted(main_->pcm);
        return true;
    }

    if (! silent)
        io::packTdm(logical, static_cast<int>(period), options_.map, -options_.mainGain, tdm_.data(), &mainDither_,
                    /*softClip=*/true);
    std::size_t done = 0;
    while (done < period)
    {
        const auto n = snd_pcm_writei(main_->pcm, tdm_.data() + done * boards::kMainPcmChannels,
                                      static_cast<snd_pcm_uframes_t>(period - done));
        if (n > 0)
        {
            done += static_cast<std::size_t>(n);
            continue;
        }
        if (n == 0)
            return true;
        if (n == -EINTR)
            continue;
        if (io::isRecoverableDmaError(static_cast<int>(n)))
        {
            if (recovered)
                return true; // bounded to 1 recovery/period; let next period pace cleanly
            if (recoverMain(static_cast<int>(n)))
                continue;
            return false;
        }
        return false; // the codec is gone (driver error)
    }
    ensurePlaybackStarted(main_->pcm);
    return true;
}

void CodecGroup::writeAux(Pcm& p, const float* left, const float* right, float gain,
                          std::vector<std::int32_t>& fallbackBytes, bool silent, io::PhonesOutput* delayed) noexcept
{
    const auto period = static_cast<std::size_t>(format_.periodFrames);
    if (p.mmap)
    {
        bool nonContiguous = false;
        bool recovered = false;
        const auto res = io::runDirectDmaChunks(
            period,
            [&](std::size_t done, std::size_t remaining, std::size_t& offset,
                std::size_t& chunkFrames) noexcept -> int {
                std::int32_t* ringPtr = nullptr;
                const int err = beginMmapChunk<std::int32_t>(p, remaining, offset, chunkFrames, ringPtr, nonContiguous);
                if (err < 0)
                    return err;
                if (silent)
                    std::memset(ringPtr, 0, chunkFrames * 2u * sizeof(std::int32_t));
                else if (delayed != nullptr)
                    delayed->pack(left != nullptr ? left + done : nullptr, right != nullptr ? right + done : nullptr,
                                  static_cast<int>(chunkFrames), gain, ringPtr, /*softClip=*/true);
                else
                    io::packS24(left != nullptr ? left + done : nullptr, right != nullptr ? right + done : nullptr,
                                static_cast<int>(chunkFrames), gain, ringPtr);
                return 0;
            },
            [&](std::size_t offset, std::size_t chunkFrames) noexcept {
                return commitMmapChunk(p.pcm, offset, chunkFrames);
            },
            [&](int) noexcept -> bool {
                if (recovered)
                    return false;
                recovered = true;
                auxDrops_.fetch_add(1, std::memory_order_relaxed);
                if (snd_pcm_prepare(p.pcm) < 0)
                    return false;
                const int count = std::max(1, format_.periods - 2);
                for (int i = 0; i < count; ++i)
                    prefillStream(p, nullptr);
                return true;
            });
        if (res.ok)
        {
            ensurePlaybackStarted(p.pcm);
            return;
        }
        if (nonContiguous)
        {
            std::array<std::int32_t, kFallbackChunkFrames * 2u> stackAux {};
            std::size_t done = res.transferred;
            while (done < period)
            {
                const std::size_t chunk = std::min(kFallbackChunkFrames, period - done);
                if (! silent)
                {
                    if (delayed != nullptr)
                        delayed->pack(left != nullptr ? left + done : nullptr,
                                      right != nullptr ? right + done : nullptr, static_cast<int>(chunk), gain,
                                      stackAux.data(), /*softClip=*/true);
                    else
                        io::packS24(left != nullptr ? left + done : nullptr,
                                    right != nullptr ? right + done : nullptr, static_cast<int>(chunk), gain,
                                    stackAux.data());
                }
                const auto n = snd_pcm_mmap_writei(p.pcm, stackAux.data(), static_cast<snd_pcm_uframes_t>(chunk));
                if (n != static_cast<snd_pcm_sframes_t>(chunk))
                {
                    if (! recovered)
                        auxDrops_.fetch_add(1, std::memory_order_relaxed);
                    if (n == -EPIPE && snd_pcm_prepare(p.pcm) >= 0)
                    {
                        const int count = std::max(1, format_.periods - 2);
                        for (int i = 0; i < count; ++i)
                            prefillStream(p, nullptr);
                        ensurePlaybackStarted(p.pcm);
                    }
                    return;
                }
                done += chunk;
            }
            ensurePlaybackStarted(p.pcm);
            return;
        }
        if (! recovered)
            auxDrops_.fetch_add(1, std::memory_order_relaxed); // full, short or an xrun: never wait for it
        return;
    }

    if (! silent)
    {
        if (delayed != nullptr)
            delayed->pack(left, right, static_cast<int>(period), gain, fallbackBytes.data(), /*softClip=*/true);
        else
            io::packS24(left, right, static_cast<int>(period), gain, fallbackBytes.data());
    }
    const auto n = snd_pcm_writei(p.pcm, fallbackBytes.data(), static_cast<snd_pcm_uframes_t>(period));
    if (n == static_cast<snd_pcm_sframes_t>(period))
    {
        ensurePlaybackStarted(p.pcm);
        return;
    }
    auxDrops_.fetch_add(1, std::memory_order_relaxed); // full, short or an xrun: never wait for it
    if (n == -EPIPE && snd_pcm_prepare(p.pcm) >= 0)
    {
        std::fill(fallbackBytes.begin(), fallbackBytes.end(), 0);
        const int count = std::max(1, format_.periods - 2);
        for (int i = 0; i < count; ++i)
            prefillStream(p, fallbackBytes.data());
        ensurePlaybackStarted(p.pcm);
    }
}

void CodecGroup::readCapture(Pcm& p, std::vector<std::int32_t>& fallbackBytes, int firstInput, float gain) noexcept
{
    const auto period = static_cast<snd_pcm_sframes_t>(format_.periodFrames);
    snd_pcm_t* pcm = p.pcm;
    auto avail = snd_pcm_avail_update(pcm);
    if (avail < 0) // an overrun (or the device is gone): restart the capture
    {
        captureGaps_.fetch_add(1, std::memory_order_relaxed);
        snd_pcm_prepare(pcm);
        snd_pcm_start(pcm);
        avail = 0;
    }
    if (avail > 2 * period) // one period behind, never more than two
        snd_pcm_forward(pcm, static_cast<snd_pcm_uframes_t>(avail - 2 * period));
    float* l = buffers_.input(firstInput);
    float* r = buffers_.input(firstInput + 1);
    if (avail >= period)
    {
        bool readOk = false;
        if (p.mmap)
        {
            bool nonContiguous = false;
            const auto res = io::runDirectDmaChunks(
                static_cast<std::size_t>(period),
                [&](std::size_t done, std::size_t remaining, std::size_t& offset,
                    std::size_t& chunkFrames) noexcept -> int {
                    const std::int32_t* ringPtr = nullptr;
                    const int err = beginMmapChunk<const std::int32_t>(p, remaining, offset, chunkFrames, ringPtr,
                                                                       nonContiguous);
                    if (err < 0)
                        return err;
                    io::unpackS24(ringPtr, static_cast<int>(chunkFrames), l + done, r + done, gain);
                    return 0;
                },
                [&](std::size_t offset, std::size_t chunkFrames) noexcept {
                    return commitMmapChunk(p.pcm, offset, chunkFrames);
                },
                [&](int) noexcept -> bool {
                    snd_pcm_prepare(pcm);
                    snd_pcm_start(pcm);
                    return false;
                });
            readOk = res.ok;
            if (! readOk && nonContiguous)
            {
                std::array<std::int32_t, kFallbackChunkFrames * 2u> stackCap {};
                std::size_t done = res.transferred;
                readOk = true;
                while (done < static_cast<std::size_t>(period))
                {
                    const std::size_t chunk = std::min(kFallbackChunkFrames, static_cast<std::size_t>(period) - done);
                    if (snd_pcm_mmap_readi(pcm, stackCap.data(), static_cast<snd_pcm_uframes_t>(chunk)) !=
                        static_cast<snd_pcm_sframes_t>(chunk))
                    {
                        readOk = false;
                        break;
                    }
                    io::unpackS24(stackCap.data(), static_cast<int>(chunk), l + done, r + done, gain);
                    done += chunk;
                }
            }
        }
        else if (snd_pcm_readi(pcm, fallbackBytes.data(), static_cast<snd_pcm_uframes_t>(period)) == period)
        {
            io::unpackS24(fallbackBytes.data(), static_cast<int>(period), l, r, gain);
            readOk = true;
        }
        if (readOk)
        {
            lastCap_[static_cast<std::size_t>(firstInput)] = l[period - 1];
            lastCap_[static_cast<std::size_t>(firstInput + 1)] = r[period - 1];
            return;
        }
    }
    captureGaps_.fetch_add(1, std::memory_order_relaxed);
    constexpr int kFade = 32;
    const int fade = std::min(kFade, static_cast<int>(period));
    const float lastL = lastCap_[static_cast<std::size_t>(firstInput)];
    const float lastR = lastCap_[static_cast<std::size_t>(firstInput + 1)];
    for (int i = 0; i < fade; ++i)
    {
        const float g = 1.0f - static_cast<float>(i + 1) / static_cast<float>(fade);
        l[i] = lastL * g;
        r[i] = lastR * g;
    }
    std::fill(l + fade, l + period, 0.0f);
    std::fill(r + fade, r + period, 0.0f);
    lastCap_[static_cast<std::size_t>(firstInput)] = 0.0f;
    lastCap_[static_cast<std::size_t>(firstInput + 1)] = 0.0f;
}

void CodecGroup::run() noexcept
{
    base::os::enableFlushToZero();
#if ! defined(NDEBUG) || defined(APP_RT_CHECKS)
    assert((! base::os::kHasHardwareFlushToZero || base::os::isFlushToZeroEnabled()) &&
           "CodecGroup audio thread missing FPSCR.FZ|DN / MXCSR.FTZ|DAZ");
#endif
    if (quit_.load(std::memory_order_acquire))
        return;
    // Prepare, prefill, and start DMA on the RT audio thread right before the period loop
    // so playback does not underrun while the RT thread is still spawning on the main thread.
    (void) snd_pcm_prepare(main_->pcm);
    if (phones_)
        (void) snd_pcm_prepare(phones_->pcm);
    if (send_)
        (void) snd_pcm_prepare(send_->pcm);
    prefill();
    for (auto* c : {lineIn_.get(), return_.get()})
        if (c != nullptr)
        {
            (void) snd_pcm_prepare(c->pcm);
            (void) snd_pcm_start(c->pcm);
        }
    const int frames = format_.periodFrames;
    const std::int64_t periodNs = static_cast<std::int64_t>(frames) * 1'000'000'000 / 44100;
    std::array<const float*, 2 * io::kTdmPairs> logical {};
    std::uint64_t index = 0;
    while (! quit_.load(std::memory_order_acquire))
    {
        if (lineIn_)
            readCapture(*lineIn_, lineBytes_, 0, 1.0f);
        if (return_)
            readCapture(*return_, returnBytes_, returnInIdx_, options_.returnGain);
        if (! allOutputsSilent_)
        {
            for (int c = 0; c < format_.outputChannels; ++c)
            {
                float* out = const_cast<float*>(buffers_.output(c));
                std::fill(out, out + frames, 0.0f);
            }
        }
        const std::int64_t begin = base::os::monotonicNs();
        callback_->process(buffers_.io(index, begin));
        const std::int64_t end = base::os::monotonicNs();
        const std::int64_t spent = end - begin;
        for (int c = 0; c < 2 * io::kTdmPairs; ++c)
            logical[static_cast<std::size_t>(c)] = buffers_.output(c);
        auto writeGatedAux = [&](Pcm& pcm, int firstOut, float gain, std::vector<std::int32_t>& bytes,
                                 bool& wasSilent, float threshold, io::PhonesOutput* delayed) noexcept {
            const float* l = buffers_.output(firstOut);
            const float* r = buffers_.output(firstOut + 1);
            if (isPairSilent(l, r, frames, threshold))
            {
                if (! pcm.mmap && ! wasSilent)
                    std::fill(bytes.begin(), bytes.end(), 0);
                wasSilent = true;
                writeAux(pcm, nullptr, nullptr, gain, bytes, true);
            }
            else
            {
                // The delay ring froze while the pair slept (writeAux wrote zeros): wipe it so wake plays no stale
                // frames — the first 64 frames after wake are silence, then the live delayed signal (SSOT-10).
                if (delayed != nullptr && wasSilent)
                    delayed->reset();
                wasSilent = false;
                writeAux(pcm, l, r, gain, bytes, false, delayed);
            }
        };
        if (phones_)
            // −phonesGain: the AK4452 phones DAC inverts phase (stock parity, SSOT-10); phonesOut_ lags MAIN by
            // exactly one 64-frame period.
            writeGatedAux(*phones_, io::kPhonesFirst, -options_.phonesGain, phonesBytes_, phonesWasSilent_,
                          base::kPhonesSleepThreshold, &phonesOut_);
        if (send_)
            writeGatedAux(*send_, sendOutIdx_, options_.sendGain, sendBytes_, sendWasSilent_,
                          base::kPhonesSleepThreshold, nullptr);
        const bool mainSilent = isLogicalSilent(logical, frames);
        if (mainSilent)
        {
            if (! main_->mmap && ! mainWasSilent_)
                std::fill(tdm_.begin(), tdm_.end(), std::int16_t {0});
            mainWasSilent_ = true;
        }
        else
        {
            mainWasSilent_ = false;
        }
        allOutputsSilent_ = mainSilent && (! phones_ || phonesWasSilent_) && (! send_ || sendWasSilent_);
        if (! writeMain(logical, mainSilent))
        {
            if (quit_.load(std::memory_order_acquire))
                return;
            APP_RTLOG_ERROR("audio", "main PCM write failed; audio stream lost");
            lost_.store(true, std::memory_order_release);
            callback_->stopped();
            return;
        }
        load_.record(spent, periodNs);
        ++index;
        periods_.fetch_add(1, std::memory_order_relaxed);
    }
}

hal::AudioStats CodecGroup::stats() const noexcept
{
    hal::AudioStats s;
    s.periods = periods_.load(std::memory_order_relaxed);
    s.xruns = xruns_.load(std::memory_order_relaxed);
    s.auxDrops = auxDrops_.load(std::memory_order_relaxed);      // PHONES / FILTER SEND periods dropped
    s.captureGaps = captureGaps_.load(std::memory_order_relaxed); // LINE IN / FILTER RETURN periods without data
    s.outputLatencyFrames = static_cast<std::int64_t>(format_.periodFrames) * format_.periods;
    s.inputLatencyFrames = lineIn_ ? format_.periodFrames : 0;
    s.load = load_.last();
    return s;
}
} // namespace platform::imx6
