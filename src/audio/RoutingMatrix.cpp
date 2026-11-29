#include "audio/RoutingMatrix.h"

#include <charconv>

namespace audio
{
namespace
{
bool parseInt(std::string_view s, int& v)
{
    const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    return r.ec == std::errc {} && r.ptr == s.data() + s.size();
}
} // namespace

std::optional<InputRef> parseInputRef(std::string_view text)
{
    if (text.substr(0, 4) != "usb:")
        return std::nullopt;
    text.remove_prefix(4);
    InputRef ref;
    std::string_view channels = text;
    if (const auto colon = text.rfind(':'); colon != std::string_view::npos)
    {
        ref.device = std::string(text.substr(0, colon));
        channels = text.substr(colon + 1);
        if (ref.device.empty())
            return std::nullopt;
    }
    const auto dash = channels.find('-');
    if (! parseInt(channels.substr(0, dash), ref.first))
        return std::nullopt;
    ref.last = ref.first;
    if (dash != std::string_view::npos && (! parseInt(channels.substr(dash + 1), ref.last) || ref.last != ref.first + 1))
        return std::nullopt;
    if (ref.first < 1 || ref.last > bridge::kMaxDeviceChannels)
        return std::nullopt;
    return ref;
}

std::string formatInputRef(const InputRef& ref)
{
    std::string s = "usb:";
    if (! ref.device.empty())
        s += ref.device + ":";
    s += std::to_string(ref.first);
    if (ref.last != ref.first)
        s += "-" + std::to_string(ref.last);
    return s;
}

void RoutingMatrix::setOutputs(const std::string& device, engine::OutPort port, std::vector<OutputDest> dests)
{
    outputs_[device][static_cast<int>(port)] = std::move(dests);
}

std::vector<OutputDest> RoutingMatrix::outputsOf(const std::string& device, engine::OutPort port,
                                                 int deviceOutputs) const
{
    if (const auto d = outputs_.find(device); d != outputs_.end())
    {
        const auto p = d->second.find(static_cast<int>(port));
        return p != d->second.end() ? p->second : std::vector<OutputDest> {};
    }
    // v1's default map: USB 1/2 = MAIN, 3/4 = OUT 3-4, 5/6 = OUT 5-6, 7/8 = OUT 7-8.
    const int k = static_cast<int>(port);
    if (port > engine::OutPort::Out78)
        return {};
    const int left = 2 * k + 1;
    if (left + 1 > deviceOutputs)
        return {};
    return {OutputDest {left, left + 1}};
}

bridge::BridgeRoute RoutingMatrix::routeFor(const std::string& device, bool currentInterface,
                                            std::uint64_t usbInputMask, int deviceInputs, int deviceOutputs) const
{
    bridge::BridgeRoute r;
    if (currentInterface)
        for (int k = 0; k < kEngineUsbInputs && k < deviceInputs; ++k)
            if ((usbInputMask >> k & 1u) != 0)
                r.addInput(k, kEngineUsbFirst + k);
    for (int p = 0; p < engine::kPorts; ++p)
    {
        const auto port = static_cast<engine::OutPort>(p);
        for (const auto& d : outputsOf(device, port, deviceOutputs))
        {
            if (d.chL >= 1 && d.chL <= deviceOutputs)
                r.setOutput(d.chL - 1, 2 * p, d.gain);
            if (d.chR >= 1 && d.chR <= deviceOutputs)
                r.setOutput(d.chR - 1, 2 * p + 1, d.gain);
        }
    }
    return r;
}
} // namespace audio
