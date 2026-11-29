#include "platform/linux/audio/JackAudioDevice.h"

#include "base/os/Fpu.h"
#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "platform/linux/audio/JackMidi.h"

#include <algorithm>
#include <cstdio>

namespace platform::linux_desktop
{
std::string jackOutputName(int channel)
{
    if (channel == 0)
        return "main_L";
    if (channel == 1)
        return "main_R";
    return "out" + std::to_string(channel + 1);
}

std::string jackInputName(int channel) { return "in_" + std::to_string(channel + 1); }

std::optional<hal::AudioDeviceInfo> probeJack(const jack::JackApi& api, const std::string& clientName)
{
    api.silence();
    int status = 0;
    jack::client_t* c = api.client_open((clientName + "-probe").c_str(), jack::kNoStartServer, &status);
    if (c == nullptr)
        return std::nullopt;
    hal::AudioDeviceInfo i;
    i.id = "jack";
    i.name = "JACK server";
    i.kind = hal::AudioDeviceKind::System;
    int captures = 0;
    if (const char** ports = api.get_ports(c, nullptr, jack::kAudioType, jack::kPortIsPhysical | jack::kPortIsOutput))
    {
        while (ports[captures] != nullptr)
            ++captures;
        api.free(static_cast<void*>(ports));
    }
    i.layouts.push_back({static_cast<double>(api.get_sample_rate(c)),
                         std::max(JackAudioDevice::kDefaultInputs, std::min(captures, JackAudioDevice::kMaxChannels)),
                         JackAudioDevice::kDefaultOutputs, {hal::SampleFormat::F32}});
    api.client_close(c);
    return i;
}

JackAudioDevice::JackAudioDevice(const jack::JackApi& api, jack::client_t* client, JackOptions options)
    : api_(api), client_(client), options_(std::move(options))
{
}

base::Result<std::unique_ptr<JackAudioDevice>> JackAudioDevice::open(const jack::JackApi& api,
                                                                    const hal::AudioRequest& request,
                                                                    const JackOptions& options)
{
    using R = base::Result<std::unique_ptr<JackAudioDevice>>;
    api.silence();
    int status = 0;
    jack::client_t* client = api.client_open(options.clientName.c_str(), jack::kNoStartServer, &status);
    if (client == nullptr)
    {
        char detail[48];
        std::snprintf(detail, sizeof detail, "jack status 0x%x", static_cast<unsigned>(status));
        return R::failure("No JACK server running", detail);
    }
    std::unique_ptr<JackAudioDevice> d(new JackAudioDevice(api, client, options));
    const int outs = request.outputChannels < 0 ? kDefaultOutputs : std::clamp(request.outputChannels, 1, kMaxChannels);
    const int ins = request.inputChannels < 0 ? kDefaultInputs : std::clamp(request.inputChannels, 0, kMaxChannels);
    for (int c = 0; c < outs; ++c)
    {
        auto* p = api.port_register(client, jackOutputName(c).c_str(), jack::kAudioType, jack::kPortIsOutput, 0);
        if (p == nullptr)
            return R::failure("Cannot register a JACK port", jackOutputName(c));
        d->outPorts_.push_back(p);
        d->outputNames_.push_back({jackOutputName(c)});
    }
    for (int c = 0; c < ins; ++c)
    {
        auto* p = api.port_register(client, jackInputName(c).c_str(), jack::kAudioType, jack::kPortIsInput, 0);
        if (p == nullptr)
            return R::failure("Cannot register a JACK port", jackInputName(c));
        d->inPorts_.push_back(p);
        d->inputNames_.push_back({jackInputName(c)});
    }
    if (options.midi && api.hasMidi())
    {
        auto* in = api.port_register(client, "midi_in", jack::kMidiType, jack::kPortIsInput, 0);
        auto* out = api.port_register(client, "midi_out", jack::kMidiType, jack::kPortIsOutput, 0);
        if (in != nullptr || out != nullptr)
            d->midi_ = std::make_shared<JackMidiPorts>(api, in, out);
    }
    d->inPtr_.assign(static_cast<std::size_t>(ins), nullptr);
    d->outPtr_.assign(static_cast<std::size_t>(outs), nullptr);

    d->format_.rate = static_cast<double>(api.get_sample_rate(client));
    d->format_.periodFrames = static_cast<int>(api.get_buffer_size(client));
    d->format_.periods = 2;
    d->format_.inputChannels = ins;
    d->format_.outputChannels = outs;
    d->format_.format = hal::SampleFormat::F32;
    d->bufferFrames_.store(d->format_.periodFrames, std::memory_order_relaxed);
    d->info_.id = "jack";
    const char* name = api.get_client_name(client);
    d->info_.name = std::string("JACK (") + (name != nullptr ? name : options.clientName.c_str()) + ")";
    d->info_.kind = hal::AudioDeviceKind::System;
    d->info_.layouts.push_back({d->format_.rate, ins, outs, {hal::SampleFormat::F32}});
    return R(std::move(d));
}

JackAudioDevice::~JackAudioDevice()
{
    stop();
    if (midi_)
        midi_->markGone();
    api_.client_close(client_);
}

std::vector<std::string> JackAudioDevice::portNames() const
{
    std::vector<std::string> out;
    for (auto* p : outPorts_)
        out.emplace_back(api_.port_name(p));
    for (auto* p : inPorts_)
        out.emplace_back(api_.port_name(p));
    return out;
}

base::Result<void> JackAudioDevice::start(hal::AudioCallback& callback)
{
    if (lost())
        return base::Result<void>::failure("The JACK server is gone", info_.name);
    if (active_)
        return {};
    callback_ = &callback;
    callback.prepare(format_);
    if (midi_)
        midi_->restart();
    api_.set_process_callback(client_, &JackAudioDevice::processThunk, this);
    api_.set_buffer_size_callback(client_, &JackAudioDevice::bufferSizeThunk, this);
    api_.set_sample_rate_callback(client_, &JackAudioDevice::sampleRateThunk, this);
    api_.set_xrun_callback(client_, &JackAudioDevice::xrunThunk, this);
    api_.on_shutdown(client_, &JackAudioDevice::shutdownThunk, this);
    if (const int r = api_.activate(client_); r != 0)
        return base::Result<void>::failure("Cannot activate the JACK client", std::to_string(r));
    active_ = true;
    if (options_.autoConnect)
        connectPhysical();
    return {};
}

void JackAudioDevice::connectPhysical()
{
    const auto connect = [&](unsigned long flags, const std::vector<jack::port_t*>& ours, bool ourIsSource)
    {
        const char** ports = api_.get_ports(client_, nullptr, jack::kAudioType, jack::kPortIsPhysical | flags);
        if (ports == nullptr)
            return;
        for (std::size_t k = 0; k < std::min<std::size_t>(ours.size(), 2) && ports[k] != nullptr; ++k)
        {
            const char* mine = api_.port_name(ours[k]);
            if (ourIsSource)
                api_.connect(client_, mine, ports[k]);
            else
                api_.connect(client_, ports[k], mine);
        }
        api_.free(static_cast<void*>(ports));
    };
    connect(jack::kPortIsInput, outPorts_, true);   // MAIN L/R → system playback 1/2
    connect(jack::kPortIsOutput, inPorts_, false);  // system capture 1/2 → in_1/in_2
}

void JackAudioDevice::stop()
{
    if (! active_)
        return;
    api_.deactivate(client_);
    active_ = false;
}

hal::AudioStats JackAudioDevice::stats() const noexcept
{
    hal::AudioStats s;
    s.periods = periods_.load(std::memory_order_relaxed);
    s.xruns = xruns_.load(std::memory_order_relaxed);
    s.load = static_cast<float>(loadPermille_.load(std::memory_order_relaxed)) / 1000.0f;
    if (api_.port_get_latency_range != nullptr)
    {
        jack::latency_range_t r {0, 0};
        if (! outPorts_.empty())
        {
            api_.port_get_latency_range(outPorts_.front(), jack::kPlaybackLatency, &r);
            s.outputLatencyFrames = r.max;
        }
        if (! inPorts_.empty())
        {
            api_.port_get_latency_range(inPorts_.front(), jack::kCaptureLatency, &r);
            s.inputLatencyFrames = r.max;
        }
    }
    return s;
}

int JackAudioDevice::processThunk(jack::nframes_t frames, void* self) noexcept
{
    static_cast<JackAudioDevice*>(self)->process(frames);
    return 0;
}

int JackAudioDevice::bufferSizeThunk(jack::nframes_t frames, void* self) noexcept
{
    static_cast<JackAudioDevice*>(self)->bufferFrames_.store(static_cast<int>(frames), std::memory_order_relaxed);
    return 0;
}

int JackAudioDevice::sampleRateThunk(jack::nframes_t rate, void* self) noexcept
{
    auto* d = static_cast<JackAudioDevice*>(self);
    // Called once at activation with the current rate; a different one means the server was reconfigured under us.
    if (static_cast<double>(rate) != d->format_.rate && ! d->lost_.exchange(true) && d->callback_ != nullptr)
        d->callback_->stopped();
    return 0;
}

int JackAudioDevice::xrunThunk(void* self) noexcept
{
    static_cast<JackAudioDevice*>(self)->xruns_.fetch_add(1, std::memory_order_relaxed);
    return 0;
}

void JackAudioDevice::shutdownThunk(void* self) noexcept
{
    auto* d = static_cast<JackAudioDevice*>(self);
    if (! d->lost_.exchange(true) && d->callback_ != nullptr)
        d->callback_->stopped();
    if (d->midi_)
        d->midi_->markGone();
}

void JackAudioDevice::process(jack::nframes_t frames) noexcept
{
    base::rt::ScopedRealtimeThread realtime;
    base::os::ScopedDenormalsOff denormals;
    const auto woke = base::os::monotonicNs();
    if (midi_)
        midi_->process(frames, woke, format_.rate);
    if (lost_.load(std::memory_order_relaxed))
    {
        for (auto* p : outPorts_)
            std::fill_n(static_cast<float*>(api_.port_get_buffer(p, frames)), frames, 0.0f);
        return;
    }
    for (std::size_t c = 0; c < outPorts_.size(); ++c)
        outPtr_[c] = static_cast<float*>(api_.port_get_buffer(outPorts_[c], frames));
    for (std::size_t c = 0; c < inPorts_.size(); ++c)
        inPtr_[c] = static_cast<const float*>(api_.port_get_buffer(inPorts_[c], frames));
    const auto total = static_cast<int>(frames);
    for (int offset = 0; offset < total;)
    {
        const int n = std::min(total - offset, kMaxChunk);
        if (offset > 0) // a long period: the callback sees chunks of at most kMaxChunk frames
        {
            for (std::size_t c = 0; c < outPorts_.size(); ++c)
                outPtr_[c] += kMaxChunk;
            for (std::size_t c = 0; c < inPorts_.size(); ++c)
                inPtr_[c] += kMaxChunk;
        }
        hal::AudioIO io;
        io.inputs = {inPtr_.data(), inPtr_.size()};
        io.outputs = {outPtr_.data(), outPtr_.size()};
        io.frames = n;
        io.periodIndex = periods_.load(std::memory_order_relaxed);
        io.wakeNs = woke;
        callback_->process(io);
        offset += n;
    }
    periods_.fetch_add(1, std::memory_order_relaxed);
    const auto spent = base::os::monotonicNs() - woke;
    const auto periodNs = static_cast<std::int64_t>(static_cast<double>(frames) * 1e9 / format_.rate);
    if (periodNs > 0)
        loadPermille_.store(static_cast<std::uint32_t>(spent * 1000 / periodNs), std::memory_order_relaxed);
}
} // namespace platform::linux_desktop
