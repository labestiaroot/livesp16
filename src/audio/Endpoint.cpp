#include "audio/Endpoint.h"

#include <algorithm>
#include <cmath>

namespace audio
{
namespace
{
bool sameRate(double a, double b) noexcept { return std::fabs(a - b) < 0.5; }

int formatRank(hal::SampleFormat f) noexcept
{
    switch (f)
    {
        case hal::SampleFormat::F32: return 0;
        case hal::SampleFormat::S32: return 1;
        case hal::SampleFormat::S24: return 2;
        case hal::SampleFormat::S24_3LE: return 3;
        case hal::SampleFormat::S16: return 4;
    }
    return 5;
}
} // namespace

hal::SampleFormat preferredFormat(const std::vector<hal::SampleFormat>& formats) noexcept
{
    if (formats.empty())
        return hal::SampleFormat::S16;
    return *std::min_element(formats.begin(), formats.end(),
                             [](auto a, auto b) { return formatRank(a) < formatRank(b); });
}

std::optional<Endpoint> chooseEndpoint(const hal::AudioDeviceInfo& device, const EndpointPolicy& policy)
{
    for (const double rate : kSecondaryRates)
    {
        if (! policy.allowHighRates && rate > 96000.0)
            break;
        if (policy.excludeRate > 0.0 && sameRate(rate, policy.excludeRate))
            continue;
        // The layout of that rate; a device may list one rate several times (altsettings): take the widest.
        const hal::RateLayout* best = nullptr;
        for (const auto& l : device.layouts)
            if (sameRate(l.rate, rate) && (l.inputChannels > 0 || l.outputChannels > 0) &&
                (best == nullptr || l.inputChannels + l.outputChannels > best->inputChannels + best->outputChannels))
                best = &l;
        if (best == nullptr)
            continue;
        Endpoint e;
        e.inputChannels = policy.maxInputs >= 0 ? std::min(policy.maxInputs, best->inputChannels) : best->inputChannels;
        e.outputChannels =
            policy.maxOutputs >= 0 ? std::min(policy.maxOutputs, best->outputChannels) : best->outputChannels;
        e.format = preferredFormat(best->formats);
        e.request.id = device.id;
        e.request.rate = rate;
        e.request.periodFrames = policy.periodFrames;
        e.request.periods = policy.periods;
        e.request.inputChannels = e.inputChannels;
        e.request.outputChannels = e.outputChannels;
        e.request.secondary = true;
        return e;
    }
    return std::nullopt;
}
} // namespace audio
