// The unit's internal audio device (see CodecGroup.h).
#include "platform/imx6/audio/CodecGroup.h"

#include "base/os/Time.h"
#include "base/threads/Spawn.h"
#include "platform/imx6/audio/AnalogLoop.h"
#include "platform/imx6/io/CodecMap.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace platform::imx6
{
struct CodecGroup::Pcm
{
    snd_pcm_t* pcm = nullptr;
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
std::string alsaError(const std::string& pcm, const char* what, int err)
{
    return pcm + ": " + what + ": " + snd_strerror(err);
}

// One stream at 44.1 kHz, `channels` × `format`, the request's period; non-blocking unless `blocking`.
base::Result<std::unique_ptr<CodecGroup::Pcm>> openPcm(const std::string& name, snd_pcm_stream_t stream,
                                                       snd_pcm_format_t format, unsigned channels, unsigned rate,
                                                       snd_pcm_uframes_t period, unsigned periods, bool blocking)
{
    using R = base::Result<std::unique_ptr<CodecGroup::Pcm>>;
    auto p = std::make_unique<CodecGroup::Pcm>();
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
        e = snd_pcm_hw_params_set_access(p->pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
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
    snd_pcm_sw_params_current(p->pcm, sw);
    snd_pcm_sw_params_set_start_threshold(p->pcm, sw, stream == SND_PCM_STREAM_PLAYBACK ? period : 1);
    snd_pcm_sw_params_set_avail_min(p->pcm, sw, period);
    if (int s = snd_pcm_sw_params(p->pcm, sw); s < 0)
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

CodecGroup::~CodecGroup() { stop(); }

base::Result<std::unique_ptr<CodecGroup>> CodecGroup::open(hal::AudioDeviceInfo info, const hal::AudioRequest& request,
                                                           const CodecOptions& options,
                                                           const base::threads::ThreadMap& map)
{
    using R = base::Result<std::unique_ptr<CodecGroup>>;
    if (std::abs(request.rate - 44100.0) > 0.5)
        return R::failure("The internal audio device runs at 44.1 kHz only", std::to_string(request.rate));
    std::unique_ptr<CodecGroup> d(new CodecGroup(std::move(info), options, map));
    const auto period = static_cast<snd_pcm_uframes_t>(std::clamp(request.periodFrames, 64, 2048));
    const auto periods = static_cast<unsigned>(std::clamp(request.periods, 2, 8));
    auto main = openPcm(options.mainPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S16_LE, boards::kMainPcmChannels,
                        44100, period, periods, true);
    if (! main)
        return main.error();
    d->main_ = std::move(main.value());
    d->format_ = {44100.0, static_cast<int>(period), static_cast<int>(periods), 0, 2 * io::kTdmPairs,
                  hal::SampleFormat::S16};
    if (! options.phonesPcm.empty() && wants(request.outputChannels, io::kPhonesFirst))
    {
        if (auto p = openPcm(options.phonesPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false))
        {
            d->phones_ = std::move(p.value());
            d->format_.outputChannels += 2;
        }
        else
            d->note_ += "PHONES unavailable (" + p.error().detail + "); ";
    }
    if (! options.lineInPcm.empty() && wants(request.inputChannels, 0))
    {
        if (auto c = openPcm(options.lineInPcm, SND_PCM_STREAM_CAPTURE, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false))
        {
            d->lineIn_ = std::move(c.value());
            d->format_.inputChannels = 2;
        }
        else
            d->note_ += "LINE IN unavailable (" + c.error().detail + "); ";
    }
    // The filter loop follows PHONES and LINE IN (its channels come after theirs).
    if (! options.loopPcm.empty() && d->phones_ && wants(request.outputChannels, io::kSendFirst))
    {
        if (auto p = openPcm(options.loopPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false))
        {
            d->send_ = std::move(p.value());
            d->format_.outputChannels += 2;
        }
        else
            d->note_ += "FILTER SEND unavailable (" + p.error().detail + "); ";
    }
    if (! options.loopPcm.empty() && d->lineIn_ && wants(request.inputChannels, 2))
    {
        if (auto c = openPcm(options.loopPcm, SND_PCM_STREAM_CAPTURE, SND_PCM_FORMAT_S24_LE, 2, 44100, period,
                             periods, false))
        {
            d->return_ = std::move(c.value());
            d->format_.inputChannels += 2;
        }
        else
            d->note_ += "FILTER RETURN unavailable (" + c.error().detail + "); ";
    }
    for (int c = 0; c < d->format_.outputChannels; ++c)
        d->outputNames_.push_back({kOutputNames[c]});
    for (int c = 0; c < d->format_.inputChannels; ++c)
        d->inputNames_.push_back({kInputNames[c]});
    d->tdm_.assign(period * boards::kMainPcmChannels, 0);
    d->phonesBytes_.assign(period * 2, 0);
    d->lineBytes_.assign(period * 2, 0);
    d->sendBytes_.assign(period * 2, 0);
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
           (note_.empty() ? "" : "; " + note_);
}

base::Result<void> CodecGroup::start(hal::AudioCallback& callback)
{
    if (thread_.joinable())
        return {};
    callback_ = &callback;
    callback.prepare(format_);
    quit_.store(false, std::memory_order_release);
    lost_.store(false, std::memory_order_release);
    snd_pcm_prepare(main_->pcm);
    if (phones_)
        snd_pcm_prepare(phones_->pcm);
    if (send_)
        snd_pcm_prepare(send_->pcm);
    prefill();
    for (auto* c : {lineIn_.get(), return_.get()})
        if (c != nullptr)
        {
            snd_pcm_prepare(c->pcm);
            snd_pcm_start(c->pcm);
        }
    auto t = base::threads::spawn(map_, base::threads::Role::Audio, [this] { run(); }, "audio");
    if (! t)
        return base::Result<void>::failure("The audio thread cannot start", t.error().detail);
    thread_ = std::move(t.value());
    return {};
}

void CodecGroup::stop()
{
    quit_.store(true, std::memory_order_release);
    if (thread_.joinable())
        thread_.join();
    for (auto* p : {return_.get(), send_.get(), lineIn_.get(), phones_.get(), main_.get()})
        if (p != nullptr)
            snd_pcm_drop(p->pcm);
}

void CodecGroup::prefill() noexcept
{
    // One period of silence ahead of the first computed one (the write below then blocks one period at most).
    std::fill(tdm_.begin(), tdm_.end(), std::int16_t {0});
    std::fill(phonesBytes_.begin(), phonesBytes_.end(), 0);
    std::fill(sendBytes_.begin(), sendBytes_.end(), 0);
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    (void) snd_pcm_writei(main_->pcm, tdm_.data(), period);
    if (phones_)
        (void) snd_pcm_writei(phones_->pcm, phonesBytes_.data(), period);
    if (send_)
        (void) snd_pcm_writei(send_->pcm, sendBytes_.data(), period);
}

bool CodecGroup::writeMain() noexcept
{
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    snd_pcm_uframes_t done = 0;
    while (done < period)
    {
        const auto n = snd_pcm_writei(main_->pcm, tdm_.data() + done * boards::kMainPcmChannels, period - done);
        if (n >= 0)
        {
            done += static_cast<snd_pcm_uframes_t>(n);
            continue;
        }
        if (n == -EINTR)
            continue;
        if (n == -EPIPE || n == -ESTRPIPE)
        {
            xruns_.fetch_add(1, std::memory_order_relaxed);
            if (snd_pcm_recover(main_->pcm, static_cast<int>(n), 1) < 0)
                return false;
            if (phones_)
                snd_pcm_prepare(phones_->pcm);
            if (send_)
                snd_pcm_prepare(send_->pcm);
            prefill();
            continue;
        }
        return false; // the codec is gone (driver error)
    }
    return true;
}

void CodecGroup::writeAux(Pcm& p, const std::int32_t* bytes) noexcept
{
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    const auto n = snd_pcm_writei(p.pcm, bytes, period);
    if (n == static_cast<snd_pcm_sframes_t>(period))
        return;
    auxDrops_.fetch_add(1, std::memory_order_relaxed); // full, short or an xrun: never wait for it
    if (n == -EPIPE)
        snd_pcm_prepare(p.pcm); // restarts at its threshold
}

void CodecGroup::readCapture(Pcm& p, std::int32_t* bytes, int firstInput, float gain) noexcept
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
    if (avail >= period && snd_pcm_readi(pcm, bytes, static_cast<snd_pcm_uframes_t>(period)) == period)
    {
        io::unpackS24(bytes, static_cast<int>(period), l, r);
        if (gain != 1.0f) // the FILTER RETURN's unity calibration (CodecOptions::returnGain)
            for (snd_pcm_sframes_t i = 0; i < period; ++i)
            {
                l[i] *= gain;
                r[i] *= gain;
            }
        return;
    }
    captureGaps_.fetch_add(1, std::memory_order_relaxed);
    std::fill(l, l + period, 0.0f);
    std::fill(r, r + period, 0.0f);
}

void CodecGroup::run() noexcept
{
    const int frames = format_.periodFrames;
    std::array<const float*, 2 * io::kTdmPairs> logical {};
    std::uint64_t index = 0;
    std::int64_t wake = base::os::monotonicNs();
    while (! quit_.load(std::memory_order_acquire))
    {
        if (lineIn_)
            readCapture(*lineIn_, lineBytes_.data(), 0, 1.0f);
        if (return_)
            readCapture(*return_, returnBytes_.data(), 2, options_.returnGain);
        for (int c = 0; c < format_.outputChannels; ++c)
        {
            float* out = const_cast<float*>(buffers_.output(c));
            std::fill(out, out + frames, 0.0f);
        }
        const std::int64_t begin = base::os::monotonicNs();
        callback_->process(buffers_.io(index, wake));
        const std::int64_t spent = base::os::monotonicNs() - begin;
        for (int c = 0; c < 2 * io::kTdmPairs; ++c)
            logical[static_cast<std::size_t>(c)] = buffers_.output(c);
        io::packTdm(logical, frames, options_.map, options_.mainGain, tdm_.data());
        if (phones_)
        {
            io::packS24(buffers_.output(io::kPhonesFirst), buffers_.output(io::kPhonesFirst + 1), frames,
                        options_.phonesGain, phonesBytes_.data());
            writeAux(*phones_, phonesBytes_.data());
        }
        if (send_)
        {
            io::packS24(buffers_.output(io::kSendFirst), buffers_.output(io::kSendFirst + 1), frames,
                        options_.sendGain, sendBytes_.data());
            writeAux(*send_, sendBytes_.data());
        }
        if (! writeMain())
        {
            lost_.store(true, std::memory_order_release);
            callback_->stopped();
            return;
        }
        const std::int64_t now = base::os::monotonicNs();
        const std::int64_t periodNs = static_cast<std::int64_t>(frames) * 1'000'000'000 / 44100;
        loadPermille_.store(static_cast<std::uint32_t>(std::clamp<std::int64_t>(spent * 1000 / periodNs, 0, 10000)),
                            std::memory_order_relaxed);
        wake = now;
        ++index;
        periods_.fetch_add(1, std::memory_order_relaxed);
    }
}

hal::AudioStats CodecGroup::stats() const noexcept
{
    hal::AudioStats s;
    s.periods = periods_.load(std::memory_order_relaxed);
    s.xruns = xruns_.load(std::memory_order_relaxed);
    s.outputLatencyFrames = static_cast<std::int64_t>(format_.periodFrames) * format_.periods;
    s.inputLatencyFrames = lineIn_ ? format_.periodFrames : 0;
    s.load = static_cast<float>(loadPermille_.load(std::memory_order_relaxed)) / 1000.0f;
    return s;
}
} // namespace platform::imx6
