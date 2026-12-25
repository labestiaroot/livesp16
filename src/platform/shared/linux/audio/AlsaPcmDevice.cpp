#include "platform/shared/linux/audio/AlsaPcmDevice.h"

#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "base/threads/Spawn.h"
#include "platform/shared/audio/PcmFormat.h"

#include <alsa/asoundlib.h>

#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace platform::shared::linux_alsa
{
struct AlsaPcmDevice::Pcm
{
    snd_pcm_t* pcm = nullptr;
    snd_pcm_format_t format = SND_PCM_FORMAT_UNKNOWN;
    unsigned channels = 0;
    ~Pcm()
    {
        if (pcm != nullptr)
        {
            snd_pcm_drop(pcm);
            snd_pcm_close(pcm);
        }
    }
};

namespace
{
using R = base::Result<std::unique_ptr<AlsaPcmDevice>>;

// Preference order: 24-bit packed (USB class-compliant interfaces, e.g. the AudioFuse) before 16-bit.
constexpr snd_pcm_format_t kFormats[] = {SND_PCM_FORMAT_FLOAT_LE, SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_S24_LE,
                                         SND_PCM_FORMAT_S24_3LE, SND_PCM_FORMAT_S16_LE};

hal::SampleFormat toHal(snd_pcm_format_t f) noexcept
{
    switch (f)
    {
    case SND_PCM_FORMAT_FLOAT_LE: return hal::SampleFormat::F32;
    case SND_PCM_FORMAT_S32_LE: return hal::SampleFormat::S32;
    case SND_PCM_FORMAT_S24_LE: return hal::SampleFormat::S24;
    case SND_PCM_FORMAT_S24_3LE: return hal::SampleFormat::S24_3LE;
    default: return hal::SampleFormat::S16;
    }
}

std::string alsaError(const char* what, int err) { return std::string(what) + ": " + snd_strerror(err); }

struct Params
{
    unsigned rate;
    snd_pcm_uframes_t period, buffer;
};

// Configures one direction. `channels` < 0: hw PCM = all, plugin = 2. `format` UNKNOWN = negotiate.
base::Result<void> configure(snd_pcm_t* pcm, int channels, snd_pcm_format_t& format, unsigned& channelsOut,
                             Params& p)
{
    snd_pcm_hw_params_t* hw = nullptr;
    snd_pcm_hw_params_alloca(&hw);
    if (int e = snd_pcm_hw_params_any(pcm, hw); e < 0)
        return base::Result<void>::failure("The audio device has no usable configuration",
                                           alsaError("hw_params_any", e));
    snd_pcm_hw_params_set_rate_resample(pcm, hw, 0);
    if (int e = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED); e < 0)
        return base::Result<void>::failure("The audio device refuses interleaved access", alsaError("set_access", e));
    // Rate before format and channels (plan §8.2): a USB interface offers formats and channel counts per altsetting,
    // i.e. per rate; choosing them first can land on an altsetting that does not have the rate (the AudioFuse's
    // 10-channel minimum belongs to its 176.4/192 kHz altsetting).
    if (int e = snd_pcm_hw_params_set_rate(pcm, hw, p.rate, 0); e < 0)
        return base::Result<void>::failure("The audio device does not run at " + std::to_string(p.rate) + " Hz",
                                           alsaError("set_rate", e));
    if (format == SND_PCM_FORMAT_UNKNOWN)
    {
        for (auto f : kFormats)
            if (snd_pcm_hw_params_test_format(pcm, hw, f) == 0)
            {
                format = f;
                break;
            }
        if (format == SND_PCM_FORMAT_UNKNOWN)
            return base::Result<void>::failure("The audio device offers no supported sample format");
    }
    if (int e = snd_pcm_hw_params_set_format(pcm, hw, format); e < 0)
        return base::Result<void>::failure("The audio device refuses the sample format", alsaError("set_format", e));
    unsigned want = 2;
    if (channels > 0)
        want = static_cast<unsigned>(channels);
    else if (snd_pcm_type(pcm) == SND_PCM_TYPE_HW)
        snd_pcm_hw_params_get_channels_max(hw, &want);
    if (int e = snd_pcm_hw_params_set_channels_near(pcm, hw, &want); e < 0)
        return base::Result<void>::failure("The audio device refuses the channel count", alsaError("set_channels", e));
    channelsOut = want;
    snd_pcm_uframes_t period = p.period;
    int dir = 0;
    if (int e = snd_pcm_hw_params_set_period_size_near(pcm, hw, &period, &dir); e < 0)
        return base::Result<void>::failure("The audio device refuses the period size", alsaError("set_period", e));
    snd_pcm_uframes_t buffer = p.buffer > 0 ? p.buffer : period * 3;
    if (int e = snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &buffer); e < 0)
        return base::Result<void>::failure("The audio device refuses the buffer size", alsaError("set_buffer", e));
    if (int e = snd_pcm_hw_params(pcm, hw); e < 0)
        return base::Result<void>::failure("The audio device refuses the configuration", alsaError("hw_params", e));
    snd_pcm_hw_params_get_period_size(hw, &period, &dir);
    snd_pcm_hw_params_get_buffer_size(hw, &buffer);
    p.period = period;
    p.buffer = buffer;

    snd_pcm_sw_params_t* sw = nullptr;
    snd_pcm_sw_params_alloca(&sw);
    snd_pcm_sw_params_current(pcm, sw);
    snd_pcm_sw_params_set_start_threshold(pcm, sw, period);
    snd_pcm_sw_params_set_avail_min(pcm, sw, period);
    if (int e = snd_pcm_sw_params(pcm, sw); e < 0)
        return base::Result<void>::failure("The audio device refuses the start settings", alsaError("sw_params", e));
    return {};
}

void toInterleaved(const shared::PlanarBuffers& b, snd_pcm_format_t f, unsigned channels, void* dst) noexcept
{
    const auto frames = static_cast<unsigned>(b.frames());
    const unsigned live = static_cast<unsigned>(b.outputCount()) < channels ? static_cast<unsigned>(b.outputCount())
                                                                             : channels;
    switch (f)
    {
    case SND_PCM_FORMAT_FLOAT_LE:
    {
        auto* out = static_cast<float*>(dst);
        for (unsigned c = 0; c < live; ++c)
        {
            const float* in = b.output(static_cast<int>(c));
            for (unsigned i = 0; i < frames; ++i)
                out[i * channels + c] = in[i];
        }
        return;
    }
    case SND_PCM_FORMAT_S24_3LE:
    {
        auto* out = static_cast<std::uint8_t*>(dst);
        for (unsigned c = 0; c < live; ++c)
        {
            const float* in = b.output(static_cast<int>(c));
            for (unsigned i = 0; i < frames; ++i)
            {
                const auto v = static_cast<std::uint32_t>(shared::toS24(in[i]));
                std::uint8_t* p = out + (i * channels + c) * 3;
                p[0] = static_cast<std::uint8_t>(v);
                p[1] = static_cast<std::uint8_t>(v >> 8);
                p[2] = static_cast<std::uint8_t>(v >> 16);
            }
        }
        return;
    }
    default:
    {
        const auto pf = f == SND_PCM_FORMAT_S16_LE   ? shared::PcmFormat::S16
                        : f == SND_PCM_FORMAT_S24_LE ? shared::PcmFormat::S24
                                                     : shared::PcmFormat::S32;
        const float* src[64];
        for (unsigned c = 0; c < live && c < 64; ++c)
            src[c] = b.output(static_cast<int>(c));
        shared::interleave(src, live < 64 ? live : 64, dst, pf, channels, 0, frames);
        return;
    }
    }
}

void fromInterleaved(const void* src, snd_pcm_format_t f, unsigned channels, shared::PlanarBuffers& b) noexcept
{
    const auto frames = static_cast<unsigned>(b.frames());
    const unsigned live = static_cast<unsigned>(b.inputCount()) < channels ? static_cast<unsigned>(b.inputCount())
                                                                            : channels;
    switch (f)
    {
    case SND_PCM_FORMAT_FLOAT_LE:
    {
        const auto* in = static_cast<const float*>(src);
        for (unsigned c = 0; c < live; ++c)
        {
            float* out = b.input(static_cast<int>(c));
            for (unsigned i = 0; i < frames; ++i)
                out[i] = in[i * channels + c];
        }
        return;
    }
    case SND_PCM_FORMAT_S24_3LE:
    {
        const auto* in = static_cast<const std::uint8_t*>(src);
        for (unsigned c = 0; c < live; ++c)
        {
            float* out = b.input(static_cast<int>(c));
            for (unsigned i = 0; i < frames; ++i)
            {
                const std::uint8_t* p = in + (i * channels + c) * 3;
                const auto v = static_cast<std::int32_t>(static_cast<std::uint32_t>(p[0]) |
                                                         static_cast<std::uint32_t>(p[1]) << 8 |
                                                         static_cast<std::uint32_t>(p[2]) << 16);
                out[i] = shared::fromS24(v);
            }
        }
        return;
    }
    default:
    {
        const auto pf = f == SND_PCM_FORMAT_S16_LE   ? shared::PcmFormat::S16
                        : f == SND_PCM_FORMAT_S24_LE ? shared::PcmFormat::S24
                                                     : shared::PcmFormat::S32;
        float* dst[64];
        for (unsigned c = 0; c < live && c < 64; ++c)
            dst[c] = b.input(static_cast<int>(c));
        shared::deinterleave(src, pf, channels, 0, live < 64 ? live : 64, dst, frames);
        return;
    }
    }
}
// The channel names the driver reports (snd_pcm_get_chmap: "FL", "FR", "RL" …); numbered when it reports none or
// only unknown positions.
std::vector<hal::ChannelInfo> channelNames(snd_pcm_t* pcm, unsigned channels, const char* prefix)
{
    auto numbered = shared::numberedChannels(prefix, static_cast<int>(channels));
#if ! defined(SND_CHMAP_API_VERSION) // alsa-lib < 1.0.27 (the unit's 1.0.25): no channel maps
    (void) pcm;
    return numbered;
#else
    snd_pcm_chmap_t* map = snd_pcm_get_chmap(pcm);
    if (map == nullptr)
        return numbered;
    bool known = map->channels == channels;
    std::vector<hal::ChannelInfo> out;
    for (unsigned i = 0; known && i < channels; ++i)
    {
        const unsigned pos = map->pos[i] & SND_CHMAP_POSITION_MASK;
        const char* name = pos == SND_CHMAP_UNKNOWN || pos == SND_CHMAP_NA ? nullptr : snd_pcm_chmap_name(
                                                                                    static_cast<snd_pcm_chmap_position>(pos));
        if (name == nullptr)
            known = false;
        else
            out.push_back({name});
    }
    std::free(map);
    return known ? out : numbered;
#endif
}
} // namespace

AlsaPcmDevice::AlsaPcmDevice(hal::AudioDeviceInfo info, const base::threads::ThreadMap& map, base::threads::Role role)
    : info_(std::move(info)), map_(map), role_(role)
{
}

AlsaPcmDevice::~AlsaPcmDevice() { stop(); }

R AlsaPcmDevice::open(hal::AudioDeviceInfo info, const std::string& name, const hal::AudioRequest& rq,
                      const base::threads::ThreadMap& map, base::threads::Role role)
{
    if (! std::isfinite(rq.rate) || rq.rate < 1.0 ||
        rq.rate > static_cast<double>(std::numeric_limits<unsigned>::max() - 1u))
        return R::failure("Invalid audio sample rate", name);
    if (rq.periodFrames <= 0 || rq.periods <= 0)
        return R::failure("Invalid audio buffer geometry", name);
    const auto reqPeriod = static_cast<std::uint64_t>(rq.periodFrames);
    const auto reqPeriods = static_cast<std::uint64_t>(rq.periods);
    if (reqPeriod > static_cast<std::uint64_t>(std::numeric_limits<snd_pcm_uframes_t>::max()) / reqPeriods)
        return R::failure("Invalid audio buffer geometry", name);
    std::unique_ptr<AlsaPcmDevice> d(new AlsaPcmDevice(std::move(info), map, role));
    d->playback_ = std::make_unique<Pcm>();
    if (int e = snd_pcm_open(&d->playback_->pcm, name.c_str(), SND_PCM_STREAM_PLAYBACK, 0); e < 0)
    {
        d->playback_->pcm = nullptr;
        const char* why = e == -EBUSY ? "The audio device is in use by another program" : "Cannot open the audio device";
        return R::failure(why, alsaError(name.c_str(), e));
    }
    Params p {static_cast<unsigned>(rq.rate + 0.5), static_cast<snd_pcm_uframes_t>(reqPeriod),
              static_cast<snd_pcm_uframes_t>(reqPeriod * reqPeriods)};
    if (auto r = configure(d->playback_->pcm, rq.outputChannels, d->playback_->format, d->playback_->channels, p);
        ! r)
        return r.error();
    if (p.period == 0 || p.buffer < p.period)
        return R::failure("The audio device returned an invalid buffer geometry", name);

    if (rq.inputChannels != 0)
    {
        auto cap = std::make_unique<Pcm>();
        if (snd_pcm_open(&cap->pcm, name.c_str(), SND_PCM_STREAM_CAPTURE, 0) == 0)
        {
            Params cp = p;
            cap->format = SND_PCM_FORMAT_UNKNOWN;
            if (configure(cap->pcm, rq.inputChannels, cap->format, cap->channels, cp))
                d->capture_ = std::move(cap);
        }
        else
            cap->pcm = nullptr;
        if (! d->capture_ && rq.inputChannels > 0)
            return R::failure("The audio device has no usable input", name);
    }

    auto& f = d->format_;
    f.rate = p.rate;
    f.periodFrames = static_cast<int>(p.period);
    f.periods = static_cast<int>(p.buffer / (p.period > 0 ? p.period : 1));
    f.outputChannels = static_cast<int>(d->playback_->channels);
    f.inputChannels = d->capture_ ? static_cast<int>(d->capture_->channels) : 0;
    f.format = toHal(d->playback_->format);
    d->latencyFrames_ = static_cast<std::int64_t>(p.buffer);
    d->inputNames_ = d->capture_ ? channelNames(d->capture_->pcm, d->capture_->channels, "In")
                                 : std::vector<hal::ChannelInfo> {};
    d->outputNames_ = channelNames(d->playback_->pcm, d->playback_->channels, "Out");
    return d;
}

base::Result<void> AlsaPcmDevice::start(hal::AudioCallback& callback)
{
    if (thread_.joinable())
        return base::Result<void>::failure("The audio device is already running");
    if (lost())
        return base::Result<void>::failure("The audio device is gone");
    callback_ = &callback;
    callback.prepare(format_);
    buffers_.allocate(format_.inputChannels, format_.outputChannels, format_.periodFrames);
    const auto frameBytes = static_cast<std::size_t>(snd_pcm_format_physical_width(playback_->format) / 8) *
                            playback_->channels;
    outBytes_.assign(frameBytes * static_cast<std::size_t>(format_.periodFrames), 0);
    silence_.assign(outBytes_.size(), 0);
    if (capture_)
        inBytes_.assign(static_cast<std::size_t>(snd_pcm_format_physical_width(capture_->format) / 8) *
                            capture_->channels * static_cast<std::size_t>(format_.periodFrames),
                        0);
    quit_.store(false, std::memory_order_relaxed);
    auto t = base::threads::spawn(map_, role_, [this] { run(); });
    if (! t)
    {
        callback_->stopped();
        callback_ = nullptr;
        return t.error();
    }
    thread_ = std::move(t.value());
    return {};
}

void AlsaPcmDevice::stop()
{
    if (! thread_.joinable())
        return;
    quit_.store(true, std::memory_order_relaxed);
    thread_.join();
    // RED-09: slave-first teardown (capture before playback) to avoid i.MX6 SSI clock deadlock.
    if (capture_)
        snd_pcm_drop(capture_->pcm);
    if (playback_)
        snd_pcm_drop(playback_->pcm);
    if (callback_ != nullptr && ! lost()) // a lost device already told the callback
        callback_->stopped();
}

hal::AudioStats AlsaPcmDevice::stats() const noexcept
{
    hal::AudioStats s;
    s.periods = periods_.load(std::memory_order_relaxed);
    s.xruns = xruns_.load(std::memory_order_relaxed);
    s.outputLatencyFrames = latencyFrames_;
    s.inputLatencyFrames = capture_ ? format_.periodFrames : 0;
    s.load = load_.last();
    return s;
}

void AlsaPcmDevice::prefill() noexcept
{
    snd_pcm_prepare(playback_->pcm);
    for (int i = 0; i < format_.periods - 1; ++i)
        snd_pcm_writei(playback_->pcm, silence_.data(), static_cast<snd_pcm_uframes_t>(format_.periodFrames));
    if (capture_)
    {
        snd_pcm_prepare(capture_->pcm);
        snd_pcm_start(capture_->pcm);
    }
}

// A running stream: waits up to kWaitMs for room / data; false = none came (a blocking read or write could hang the
// thread for good on a device that stopped delivering). Any other state: true (the call itself starts the stream,
// or reports what is wrong).
static bool ready(snd_pcm_t* pcm) noexcept
{
    constexpr int kWaitMs = 200;
    return snd_pcm_state(pcm) != SND_PCM_STATE_RUNNING || snd_pcm_wait(pcm, kWaitMs) != 0;
}

// Writes one period (blocking). False when the device is gone.
bool AlsaPcmDevice::writePeriod(const void* data) noexcept
{
    const auto frameBytes = outBytes_.size() / static_cast<std::size_t>(format_.periodFrames);
    auto* p = static_cast<const std::uint8_t*>(data);
    auto left = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    while (left > 0 && ! quit_.load(std::memory_order_relaxed))
    {
        if (! ready(playback_->pcm))
            continue; // nothing moved for kWaitMs: look at quit_ again (stop() must never wait on a stuck device)
        const auto n = snd_pcm_writei(playback_->pcm, p, left);
        if (n >= 0)
        {
            left -= static_cast<snd_pcm_uframes_t>(n);
            p += static_cast<std::size_t>(n) * frameBytes;
            continue;
        }
        if (n == -EAGAIN || n == -EINTR)
            continue;
        if (n == -EPIPE || n == -ESTRPIPE)
        {
            xruns_.fetch_add(1, std::memory_order_relaxed);
            if (snd_pcm_recover(playback_->pcm, static_cast<int>(n), 1) < 0)
                return false;
            prefill();
            return true; // drop the rest of this period
        }
        return false; // -ENODEV, -EIO, -EBADFD: unplugged or broken
    }
    return left == 0;
}

bool AlsaPcmDevice::readPeriod() noexcept
{
    auto* p = inBytes_.data();
    const auto frameBytes = inBytes_.size() / static_cast<std::size_t>(format_.periodFrames);
    auto left = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    while (left > 0 && ! quit_.load(std::memory_order_relaxed))
    {
        if (! ready(capture_->pcm))
            continue;
        const auto n = snd_pcm_readi(capture_->pcm, p, left);
        if (n >= 0)
        {
            left -= static_cast<snd_pcm_uframes_t>(n);
            p += static_cast<std::size_t>(n) * frameBytes;
            continue;
        }
        if (n == -EAGAIN || n == -EINTR)
            continue;
        if (n == -EPIPE || n == -ESTRPIPE)
        {
            xruns_.fetch_add(1, std::memory_order_relaxed);
            if (snd_pcm_recover(capture_->pcm, static_cast<int>(n), 1) < 0)
                return false;
            snd_pcm_start(capture_->pcm);
            std::memset(inBytes_.data(), 0, inBytes_.size());
            return true;
        }
        return false;
    }
    return left == 0;
}

void AlsaPcmDevice::run() noexcept
{
    base::rt::ScopedRealtimeThread realtime;
    const auto periodNs =
        static_cast<std::int64_t>(static_cast<double>(format_.periodFrames) * 1e9 / format_.rate + 0.5);
    prefill();
    std::uint64_t index = 0;
    while (! quit_.load(std::memory_order_relaxed))
    {
        if (capture_)
        {
            if (! readPeriod())
                break;
            fromInterleaved(inBytes_.data(), capture_->format, capture_->channels, buffers_);
        }
        const auto woke = base::os::monotonicNs();
        callback_->process(buffers_.io(index++, woke));
        toInterleaved(buffers_, playback_->format, playback_->channels, outBytes_.data());
        const auto spent = base::os::monotonicNs() - woke;
        load_.record(spent, periodNs);
        if (! writePeriod(outBytes_.data()))
            break;
        periods_.fetch_add(1, std::memory_order_relaxed);
    }
    if (! quit_.load(std::memory_order_relaxed))
    {
        lost_.store(true, std::memory_order_relaxed);
        callback_->stopped();
    }
}
} // namespace platform::shared::linux_alsa
