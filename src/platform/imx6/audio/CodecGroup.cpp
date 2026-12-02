// The unit's internal audio device (see CodecGroup.h).
#include "platform/imx6/audio/CodecGroup.h"

#include "base/os/Memory.h"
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
    bool mmap = false;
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

inline snd_pcm_sframes_t pcmWritei(const CodecGroup::Pcm& p, const void* data, snd_pcm_uframes_t frames) noexcept
{
    return p.mmap ? snd_pcm_mmap_writei(p.pcm, data, frames) : snd_pcm_writei(p.pcm, data, frames);
}

inline snd_pcm_sframes_t pcmReadi(const CodecGroup::Pcm& p, void* data, snd_pcm_uframes_t frames) noexcept
{
    return p.mmap ? snd_pcm_mmap_readi(p.pcm, data, frames) : snd_pcm_readi(p.pcm, data, frames);
}

bool isPairSilent(const float* l, const float* r, int frames) noexcept
{
    for (int i = 0; i < frames; ++i)
        if (l[i] != 0.0f || r[i] != 0.0f)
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
    snd_pcm_sw_params_current(p->pcm, sw);
    const unsigned prefillPeriods = stream == SND_PCM_STREAM_PLAYBACK ? std::max(1u, periods - 1u) : 1u;
    snd_pcm_sw_params_set_start_threshold(p->pcm, sw,
                                          stream == SND_PCM_STREAM_PLAYBACK ? period * prefillPeriods : 1);
    snd_pcm_sw_params_set_avail_min(p->pcm, sw, period);
    if (stream == SND_PCM_STREAM_PLAYBACK)
    {
        // Match stock EP085_Main_R (0x0058eea0) silence handling on playback streams.
        snd_pcm_uframes_t boundary = 0;
        snd_pcm_sw_params_get_boundary(sw, &boundary);
        snd_pcm_sw_params_set_silence_threshold(p->pcm, sw, 0);
        snd_pcm_sw_params_set_silence_size(p->pcm, sw, boundary);
    }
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
    const auto period = static_cast<snd_pcm_uframes_t>(std::clamp(request.periodFrames, 32, 2048));
    const auto periods = static_cast<unsigned>(std::clamp(request.periods, 2, 8));
    auto main = openPcm(options.mainPcm, SND_PCM_STREAM_PLAYBACK, SND_PCM_FORMAT_S16_LE, boards::kMainPcmChannels,
                        44100, period, periods, true, options.mmap);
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
    sendWasSilent_ = false;
    lastCap_.fill(0.0f);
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
    // Prefill periods - 1 silence periods (2 periods = 11.6 ms at periods == 3) ahead of the first computed one,
    // matching start_threshold both at initial start and after -EPIPE recovery.
    std::fill(tdm_.begin(), tdm_.end(), std::int16_t {0});
    std::fill(phonesBytes_.begin(), phonesBytes_.end(), 0);
    std::fill(sendBytes_.begin(), sendBytes_.end(), 0);
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    const int count = std::max(1, format_.periods - 1);
    for (int i = 0; i < count; ++i)
    {
        (void) pcmWritei(*main_, tdm_.data(), period);
        if (phones_)
            (void) pcmWritei(*phones_, phonesBytes_.data(), period);
        if (send_)
            (void) pcmWritei(*send_, sendBytes_.data(), period);
    }
}

bool CodecGroup::writeMain() noexcept
{
    const auto period = static_cast<snd_pcm_uframes_t>(format_.periodFrames);
    snd_pcm_uframes_t done = 0;
    while (done < period)
    {
        const auto n = pcmWritei(*main_, tdm_.data() + done * boards::kMainPcmChannels, period - done);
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
    const auto n = pcmWritei(p, bytes, period);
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
    if (avail >= period && pcmReadi(p, bytes, static_cast<snd_pcm_uframes_t>(period)) == period)
    {
        io::unpackS24(bytes, static_cast<int>(period), l, r, gain);
        lastCap_[static_cast<std::size_t>(firstInput)] = l[period - 1];
        lastCap_[static_cast<std::size_t>(firstInput + 1)] = r[period - 1];
        return;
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
    const int frames = format_.periodFrames;
    std::array<const float*, 2 * io::kTdmPairs> logical {};
    std::uint64_t index = 0;
    std::int64_t wake = base::os::monotonicNs();
    while (! quit_.load(std::memory_order_acquire))
    {
        if (lineIn_)
            readCapture(*lineIn_, lineBytes_.data(), 0, 1.0f);
        if (return_)
            readCapture(*return_, returnBytes_.data(), returnInIdx_, options_.returnGain);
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
            const float* sendL = buffers_.output(sendOutIdx_);
            const float* sendR = buffers_.output(sendOutIdx_ + 1);
            if (isPairSilent(sendL, sendR, frames))
            {
                if (! sendWasSilent_)
                {
                    std::fill(sendBytes_.begin(), sendBytes_.end(), 0);
                    sendWasSilent_ = true;
                }
            }
            else
            {
                sendWasSilent_ = false;
                io::packS24(sendL, sendR, frames, options_.sendGain, sendBytes_.data());
            }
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
        load_.record(spent, periodNs);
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
    s.load = load_.last();
    return s;
}
} // namespace platform::imx6
