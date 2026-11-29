// Which device channels feed which engine inputs and outputs (plan §8.5) — message thread; its result per device is
// the immutable BridgeRoute snapshot a SecondaryBridge swaps in at a period boundary (with its 64/256 fade), and the
// channel masks the bridge converts (convert only what is routed).
//
//   inputs   an input reference names a device and 1–2 of its capture channels: stored "usb:<key>:3-4" / "usb:<key>:3",
//            key = the device id after "usb:" (name|usbid; the usbid itself contains ':', so the channels follow the
//            LAST ':'). The legacy "usb:3-4" (no key) means the current interface. The engine's USB inputs 1 … 32
//            (engine inputs 4 … 35, model/InputCodes.h) belong to the current interface: its routed channels are the
//            USB channels the project's inputs use (a mask the app derives from the THRU / sampling input codes).
//   outputs  each logical output port (engine::OutPort) → a list of {device, chL, chR, gain, delay}; the USB maps
//            are stored per interface, so a re-plugged interface gets its own map back. An interface without a
//            stored map gets the v1 default: USB 1/2 = MAIN, 3/4 = OUT 3-4, 5/6 = OUT 5-6, 7/8 = OUT 7-8 (as far as
//            it has channels).
//   delay    stored, not applied yet (the internal-vs-USB offset compensation of §8.5 is open).
#pragma once

#include "audio/bridge/BridgeTypes.h"
#include "engine/Topology.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace audio
{
inline constexpr int kEngineUsbFirst = 4;  // engine input of USB 1 (model/InputCodes.h kInUsbFirst)
inline constexpr int kEngineUsbInputs = 32;

struct InputRef
{
    std::string device; // the key after "usb:" ("" = the current interface)
    int first = 1;      // 1-based capture channel
    int last = 1;       // == first (mono) or first + 1 (a pair)
};
std::optional<InputRef> parseInputRef(std::string_view text);
std::string formatInputRef(const InputRef& ref);

struct OutputDest
{
    int chL = 1, chR = 2; // 1-based playback channels of the device (chR 0 = mono: the left side only)
    float gain = 1.0f;
    int delayFrames = 0;  // stored for the latency compensation (not applied yet)
};

class RoutingMatrix
{
public:
    // The output map of one interface (by device id); replaces what was stored.
    void setOutputs(const std::string& device, engine::OutPort port, std::vector<OutputDest> dests);
    bool hasOutputMap(const std::string& device) const { return outputs_.count(device) != 0; }
    // The stored map, or the v1 default for a device with `deviceOutputs` playback channels.
    std::vector<OutputDest> outputsOf(const std::string& device, engine::OutPort port, int deviceOutputs) const;

    // The bridge route of a device. `usbInputMask` bit k = USB input k + 1 is used (only the current interface has
    // engine inputs; inputs of other devices by key have no engine slot yet — open).
    bridge::BridgeRoute routeFor(const std::string& device, bool currentInterface, std::uint64_t usbInputMask,
                                 int deviceInputs, int deviceOutputs) const;

private:
    std::map<std::string, std::map<int, std::vector<OutputDest>>> outputs_;
};
} // namespace audio
