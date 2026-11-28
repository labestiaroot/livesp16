#include "platform/linux/audio/LinuxAudioSystem.h"

#include "platform/shared/Settings.h"
#include "platform/shared/audio/SoftwareDevices.h"
#include "platform/shared/linux/audio/AlsaCards.h"
#include "platform/shared/linux/audio/AlsaPcmDevice.h"

#include <alsa/asoundlib.h>

#include <algorithm>

#include "platform/linux/audio/JackApi.h"
#if APP_LINUX_JACK
#include "platform/linux/audio/JackAudioDevice.h"
#include "platform/linux/audio/JackMidi.h"
#endif

namespace platform::linux_desktop
{
namespace alsa = platform::shared::linux_alsa;

namespace
{
hal::AudioDeviceInfo systemDefault()
{
    hal::AudioDeviceInfo i;
    i.id = "default";
    i.name = "System default (sound server)";
    i.kind = hal::AudioDeviceKind::System;
    for (double r : {44100.0, 48000.0, 88200.0, 96000.0})
        i.layouts.push_back({r, 2, 2, {hal::SampleFormat::F32}});
    return i;
}

// Rates and channel counts of a hw PCM, asked of ALSA without starting it (busy: nothing).
std::vector<hal::RateLayout> probeHw(const std::string& name)
{
    std::vector<hal::RateLayout> out;
    for (const unsigned rate : alsa::kCandidateRates)
    {
        hal::RateLayout l;
        l.rate = rate;
        for (const auto stream : {SND_PCM_STREAM_PLAYBACK, SND_PCM_STREAM_CAPTURE})
        {
            snd_pcm_t* pcm = nullptr;
            if (snd_pcm_open(&pcm, name.c_str(), stream, SND_PCM_NONBLOCK) < 0)
                continue;
            snd_pcm_hw_params_t* hw = nullptr;
            snd_pcm_hw_params_alloca(&hw);
            unsigned channels = 0;
            if (snd_pcm_hw_params_any(pcm, hw) >= 0 && snd_pcm_hw_params_set_rate(pcm, hw, rate, 0) >= 0)
                snd_pcm_hw_params_get_channels_max(hw, &channels);
            snd_pcm_close(pcm);
            (stream == SND_PCM_STREAM_PLAYBACK ? l.outputChannels : l.inputChannels) = static_cast<int>(channels);
        }
        if (l.outputChannels > 0 || l.inputChannels > 0)
            out.push_back(l);
    }
    return out;
}
} // namespace

std::vector<double> masterRateOrder(double requested)
{
    std::vector<double> out {requested};
    for (const double r : {44100.0, 88200.0, 48000.0, 96000.0})
        if (r != requested)
            out.push_back(r);
    return out;
}

LinuxAudioSystem::LinuxAudioSystem(const base::threads::ThreadMap& map, const hal::PlatformSettings& settings)
    : map_(map), settings_(settings), watch_({"sound"})
{
}

LinuxAudioSystem::~LinuxAudioSystem() = default;

#if APP_LINUX_JACK
const jack::JackApi* LinuxAudioSystem::jackApi()
{
    if (! jackTried_)
    {
        jackTried_ = true;
        if (shared::settingBool(settings_, "jack", true))
            if (auto api = jack::loadJack(jackLibrary_, shared::setting(settings_, "jack_library")))
                jack_ = std::make_unique<jack::JackApi>(api.value());
    }
    return jack_.get();
}
#else
const jack::JackApi* LinuxAudioSystem::jackApi() { return nullptr; }
#endif

std::vector<hal::AudioDeviceInfo> LinuxAudioSystem::list()
{
    std::vector<hal::AudioDeviceInfo> out {systemDefault()};
#if APP_LINUX_JACK
    if (const auto* api = jackApi())
        if (auto j = probeJack(*api, shared::setting(settings_, "jack_client", "livesp16")))
            out.push_back(std::move(*j));
#endif
    const auto cards = alsa::parseAlsaCards(alsa::readProcText("/proc/asound/cards"));
    for (int card = -1; snd_card_next(&card) == 0 && card >= 0;)
    {
        snd_ctl_t* ctl = nullptr;
        const std::string hw = "hw:" + std::to_string(card);
        if (snd_ctl_open(&ctl, hw.c_str(), 0) < 0)
            continue;
        snd_ctl_card_info_t* info = nullptr;
        snd_ctl_card_info_alloca(&info);
        if (snd_ctl_card_info(ctl, info) < 0)
        {
            snd_ctl_close(ctl);
            continue;
        }
        const std::string cardId = snd_ctl_card_info_get_id(info);
        const std::string cardName = snd_ctl_card_info_get_name(info);
        const auto known = std::find_if(cards.begin(), cards.end(), [&](const auto& c) { return c.id == cardId; });
        const bool usb = known != cards.end() && known->usbAudio();
        for (int dev = -1; snd_ctl_pcm_next_device(ctl, &dev) == 0 && dev >= 0;)
        {
            snd_pcm_info_t* pi = nullptr;
            snd_pcm_info_alloca(&pi);
            snd_pcm_info_set_device(pi, static_cast<unsigned>(dev));
            snd_pcm_info_set_subdevice(pi, 0);
            snd_pcm_info_set_stream(pi, SND_PCM_STREAM_PLAYBACK);
            const bool playback = snd_ctl_pcm_info(ctl, pi) >= 0;
            snd_pcm_info_set_stream(pi, SND_PCM_STREAM_CAPTURE);
            const bool capture = snd_ctl_pcm_info(ctl, pi) >= 0;
            if (! playback && ! capture)
                continue;
            hal::AudioDeviceInfo d;
            const std::string pcmName = "hw:CARD=" + cardId + ",DEV=" + std::to_string(dev);
            d.id = "alsa:" + pcmName;
            d.name = cardName + " (" + std::string(snd_pcm_info_get_name(pi)) + ")";
            d.kind = usb ? hal::AudioDeviceKind::Usb : hal::AudioDeviceKind::System;
            if (usb && dev == 0)
                d.layouts = alsa::rateLayouts(
                    alsa::parseUsbStream(alsa::readProcText("/proc/asound/card" + std::to_string(card) + "/stream0")),
                    alsa::kCandidateRates);
            if (d.layouts.empty())
                d.layouts = probeHw(pcmName);
            d.canBeMaster = playback;
            out.push_back(std::move(d));
        }
        snd_ctl_close(ctl);
    }
    for (auto& s : shared::softwareDevices())
        out.push_back(std::move(s));
    return out;
}

base::Result<std::unique_ptr<hal::AudioDevice>> LinuxAudioSystem::open(const hal::AudioRequest& request)
{
    using R = base::Result<std::unique_ptr<hal::AudioDevice>>;
    if (shared::isSoftwareDevice(request.id))
        return shared::openSoftwareDevice(request, map_);
#if APP_LINUX_JACK
    if (request.id == "jack")
    {
        const auto* api = jackApi();
        if (api == nullptr)
            return R::failure("JACK is not available", "libjack.so.0 not found or jack=off");
        JackOptions o;
        o.clientName = shared::setting(settings_, "jack_client", "livesp16");
        o.autoConnect = shared::settingBool(settings_, "jack_connect", true);
        o.midi = shared::settingBool(settings_, "jack_midi", true);
        auto d = JackAudioDevice::open(*api, request, o);
        if (! d)
            return d.error();
        jackMidi_ = d.value()->midi();
        return std::unique_ptr<hal::AudioDevice>(std::move(d.value()));
    }
#endif
    std::string pcm;
    hal::AudioDeviceInfo info;
    if (request.id == "default")
    {
        pcm = "default";
        info = systemDefault();
    }
    else if (request.id.starts_with("alsa:"))
    {
        pcm = request.id.substr(5);
        info.id = request.id;
        info.name = pcm;
        info.kind = hal::AudioDeviceKind::System;
    }
    else
        return R::failure("Audio device not found", request.id);
    const auto role = request.secondary ? base::threads::Role::UsbAudio : base::threads::Role::Audio;
    // A secondary opens at the rate the device manager chose; a master falls back to the next rate when the card does
    // not run at the one asked for.
    const auto rates = request.secondary ? std::vector<double> {request.rate} : masterRateOrder(request.rate);
    base::Error first;
    for (const double rate : rates)
    {
        auto at = request;
        at.rate = rate;
        auto d = alsa::AlsaPcmDevice::open(info, pcm, at, map_, role);
        if (d)
            return std::unique_ptr<hal::AudioDevice>(std::move(d.value()));
        if (rate == rates.front())
            first = d.error();
        if (! d.error().message.starts_with("The audio device does not run at"))
            break; // busy, gone, no format: another rate does not help
    }
    return first;
}
} // namespace platform::linux_desktop
