// The unit's audio devices (see Imx6AudioSystem.h).
#include "platform/imx6/audio/Imx6AudioSystem.h"

#include "platform/imx6/io/CodecMap.h"
#include "platform/shared/Settings.h"
#include "platform/shared/audio/SoftwareDevices.h"
#include "platform/shared/linux/audio/AlsaCards.h"
#include "platform/shared/linux/audio/AlsaPcmDevice.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace platform::imx6
{
namespace
{
namespace alsa = shared::linux_alsa;

std::string pcmSetting(const hal::PlatformSettings& s, const char* key, const char* fallback)
{
    auto v = shared::setting(s, key, fallback);
    return v == "none" || v == "0" ? std::string() : v;
}

// A linear gain setting: `fallback` when absent, malformed, or non-finite, else clamped to [0, most].
float gainSetting(const hal::PlatformSettings& s, const char* key, float fallback = 0.5f, float most = 1.0f)
{
    const auto v = shared::setting(s, key);
    if (v.empty())
        return fallback;
    char* end = nullptr;
    const double parsed = std::strtod(v.c_str(), &end);
    if (end == v.c_str() || ! std::isfinite(parsed) ||
        std::fabs(parsed) > static_cast<double>(std::numeric_limits<float>::max()))
        return fallback;
    return std::clamp(static_cast<float>(parsed), 0.0f, most);
}
} // namespace

Imx6AudioSystem::Imx6AudioSystem(const base::threads::ThreadMap& map, const hal::PlatformSettings& settings)
    : map_(map)
{
    codec_.mainPcm = pcmSetting(settings, "main_pcm", boards::kMainPcm);
    codec_.phonesPcm = pcmSetting(settings, "phones_pcm", boards::kPhonesPcm);
    codec_.lineInPcm = pcmSetting(settings, "line_in_pcm", boards::kPhonesPcm);
    codec_.loopPcm = pcmSetting(settings, "filter_loop", boards::kLoopPcm);
    codec_.mainGain = gainSetting(settings, "main_gain");
    codec_.phonesGain = gainSetting(settings, "phones_gain");
    codec_.sendGain = gainSetting(settings, "filter_send_gain");
    // Calibrated unity makeup gain (Layer 1 sp16-atlas: 2.1672f) when sendGain == 0.5f, else 1/sendGain.
    const float defaultReturnGain =
        (codec_.sendGain == 0.5f) ? CodecOptions {}.returnGain : (codec_.sendGain > 0.0f ? 1.0f / codec_.sendGain : 1.0f);
    codec_.returnGain = gainSetting(settings, "filter_return_gain", defaultReturnGain, 8.0f);
    if (const auto m = shared::setting(settings, "audio_map"); ! m.empty())
        mapNote_ = io::parseTdmMap(m, codec_.map) ? "audio_map " + m : "audio_map " + m + " IGNORED (bad syntax)";
    if (const auto prof = shared::setting(settings, "audio_profile"); ! prof.empty())
    {
        if (const auto* p = io::findLatencyProfile(prof))
        {
            profile_ = *p;
            hasProfile_ = true;
            lastPeriodFrames_ = p->periodFrames;
            lastPeriods_ = p->periods;
            lastLatencyMs_ = p->roundTripMs;
            profileNote_ = std::string("audio_profile ") + p->name;
        }
        else
        {
            profileNote_ = "audio_profile " + prof + " IGNORED (unknown)";
        }
    }
    hasPeriodOverride_ = settings.contains("audio_period");
    hasPeriodsOverride_ = settings.contains("audio_periods");
    codec_.mmap = shared::settingBool(settings, "audio_mmap", true);
    if (shared::settingBool(settings, "filter_board", true))
    {
        loop_ = std::make_unique<Imx6AnalogLoop>();
        codec_.loop = loop_.get();
    }
}

hal::AudioDeviceInfo Imx6AudioSystem::internal() const
{
    hal::AudioDeviceInfo i;
    i.id = "default";
    i.name = "Internal (MAIN, OUT 3-8, PHONES, LINE IN, FILTER LOOP)";
    i.kind = hal::AudioDeviceKind::Internal;
    const bool phones = ! codec_.phonesPcm.empty(), lineIn = ! codec_.lineInPcm.empty(), loop = ! codec_.loopPcm.empty();
    i.layouts = {{44100.0, lineIn ? (loop ? 4 : 2) : 0, 2 * io::kTdmPairs + (phones ? (loop ? 4 : 2) : 0),
                  {hal::SampleFormat::S16, hal::SampleFormat::S24}}};
    return i;
}

std::vector<hal::AudioDeviceInfo> Imx6AudioSystem::list()
{
    std::vector<hal::AudioDeviceInfo> out {internal()};
    const auto cards = alsa::parseAlsaCards(alsa::readProcText("/proc/asound/cards"));
    for (const auto& c : cards)
    {
        if (! c.usbAudio())
            continue;
        hal::AudioDeviceInfo d;
        d.id = "alsa:hw:CARD=" + c.id + ",DEV=0";
        d.name = c.name;
        d.kind = hal::AudioDeviceKind::Usb;
        d.layouts = alsa::rateLayouts(
            alsa::parseUsbStream(alsa::readProcText("/proc/asound/card" + std::to_string(c.index) + "/stream0")),
            alsa::kCandidateRates);
        out.push_back(std::move(d));
    }
    for (auto& s : shared::softwareDevices())
        out.push_back(std::move(s));
    return out;
}

base::Result<std::unique_ptr<hal::AudioDevice>> Imx6AudioSystem::open(const hal::AudioRequest& request)
{
    using R = base::Result<std::unique_ptr<hal::AudioDevice>>;
    if (shared::isSoftwareDevice(request.id))
        return shared::openSoftwareDevice(request, map_);
    if (request.id == "default" || request.id == "int")
    {
        hal::AudioRequest eff = request;
        if (hasProfile_)
        {
            if (! hasPeriodOverride_)
                eff.periodFrames = profile_.periodFrames;
            if (! hasPeriodsOverride_)
                eff.periods = profile_.periods;
        }
        eff.periodFrames = std::clamp(eff.periodFrames, 32, 2048);
        eff.periods = std::clamp(eff.periods, 2, 8);
        auto d = CodecGroup::open(internal(), eff, codec_, map_);
        if (! d)
            return d.error();
        const auto& fmt = d.value()->format();
        lastPeriodFrames_ = fmt.periodFrames;
        lastPeriods_ = fmt.periods;
        const int sr = fmt.rate > 1.0 ? static_cast<int>(std::lround(fmt.rate)) : 44100;
        lastLatencyMs_ = io::audioLatencyMs(fmt.periodFrames, fmt.periods, sr);
        return std::unique_ptr<hal::AudioDevice>(std::move(d.value()));
    }
    if (request.id.starts_with("alsa:"))
    {
        hal::AudioDeviceInfo info;
        info.id = request.id;
        info.name = request.id.substr(5);
        info.kind = hal::AudioDeviceKind::Usb;
        auto d = alsa::AlsaPcmDevice::open(info, request.id.substr(5), request, map_,
                                           request.secondary ? base::threads::Role::UsbAudio
                                                             : base::threads::Role::Audio);
        if (! d)
            return d.error();
        return std::unique_ptr<hal::AudioDevice>(std::move(d.value()));
    }
    return R::failure("Audio device not found", request.id);
}

std::string Imx6AudioSystem::describe() const
{
    std::string latency;
    if (lastPeriodFrames_ > 0 && lastPeriods_ > 0)
    {
        char buf[64] {};
        std::snprintf(buf, sizeof(buf), ", %dx%d (%.2f ms RTT)", lastPeriodFrames_, lastPeriods_,
                      static_cast<double>(lastLatencyMs_));
        latency = buf;
    }
    std::string notes = mapNote_;
    if (! profileNote_.empty())
        notes += (notes.empty() ? "" : "; ") + profileNote_;
    return "audio " + codec_.mainPcm + (codec_.phonesPcm.empty() ? "" : " + " + codec_.phonesPcm) +
           (notes.empty() ? "" : " (" + notes + ")") + latency + (loop_ ? ", filter board on" : ", filter board off");
}
} // namespace platform::imx6
