// Plain data of the secondary-device bridge (plan §8.2, §8.5): the per-device routing snapshot the master and the
// device thread read, and the statistics the GUI rows show (UTILITY › AUDIO DEVICE: LATENCY, DRIFT, DROPS).
#pragma once

#include <array>
#include <cstdint>

namespace audio::bridge
{
inline constexpr int kMaxDeviceChannels = 64; // channel masks are 64-bit

// Which device channels a bridge converts and where they go. Immutable once published (ObjectSwap).
struct BridgeRoute
{
    struct Input
    {
        int deviceChannel = 0; // capture channel of the device (0-based)
        int engineInput = 0;   // engine input channel it feeds (model/InputCodes.h numbering)
    };
    struct Output
    {
        int engineOutput = -1; // engine logical output channel (2 · OutPort + side), −1 = silent
        float gain = 1.0f;
    };

    int inputCount = 0;
    std::array<Input, kMaxDeviceChannels> inputs {};
    std::array<Output, kMaxDeviceChannels> outputs {}; // indexed by the device's playback channel

    std::uint64_t outputMask() const noexcept
    {
        std::uint64_t m = 0;
        for (int c = 0; c < kMaxDeviceChannels; ++c)
            if (outputs[static_cast<std::size_t>(c)].engineOutput >= 0)
                m |= std::uint64_t {1} << c;
        return m;
    }
    bool addInput(int deviceChannel, int engineInput) noexcept
    {
        if (inputCount >= kMaxDeviceChannels || deviceChannel < 0 || deviceChannel >= kMaxDeviceChannels)
            return false;
        inputs[static_cast<std::size_t>(inputCount++)] = {deviceChannel, engineInput};
        return true;
    }
    bool setOutput(int deviceChannel, int engineOutput, float gain = 1.0f) noexcept
    {
        if (deviceChannel < 0 || deviceChannel >= kMaxDeviceChannels)
            return false;
        outputs[static_cast<std::size_t>(deviceChannel)] = {engineOutput, gain};
        return true;
    }
};

enum class BridgeState : std::uint8_t
{
    Idle,     // not started
    Priming,  // waiting for the capture ring to reach its target (silence meanwhile)
    Running,  // converting
    Stopping, // fading out on request (routing removed, USE INTERNAL, master restart)
    Quiet,    // faded out after a stop request; the device can be closed
    Lost,     // the device is gone (unplug or fatal error); its inputs are absent
};

// What the GUI shows for one secondary device. Frames are master-rate frames unless noted.
struct BridgeStats
{
    BridgeState state = BridgeState::Idle;
    bool locked = false;          // the drift loop left acquisition
    bool pinned = false;          // the correction sits at its ±1000 ppm clamp (a fault)
    double ppm = 0.0;             // the device clock's offset: the correction averaged over ~2 s (DRIFT)
    double correctionPpm = 0.0;   // the ratio correction applied this period
    std::uint64_t drops = 0;      // capture ring ran dry (each one = fade out, re-prime, fade in) (DROPS)
    std::uint64_t playDrops = 0;  // playback ring ran dry on the device side
    std::uint64_t overflows = 0;  // a ring was full (the other side stalled)
    int captureFill = 0;          // device frames in the capture ring at the last period
    int captureTarget = 0;        // device frames
    int burst = 0;                // the largest delivery seen (device frames)
    int playFill = 0, playTarget = 0;
    double inputLatencyMs = 0.0;  // ring + converter, without the device's own queue (LATENCY in)
    double outputLatencyMs = 0.0; // ring + converter; the device manager adds the device's queue (LATENCY out)
    double deviceRate = 0.0;
    std::uint64_t masterPeriods = 0;
    bool faded = false;           // Lost or Quiet and silent: the master no longer needs it (it may be retired)
    std::uint64_t devicePeriods = 0; // periods the device thread has run (a device that stops streaming stops these)
    bool heardSignal = false;     // the capture has carried a non-zero sample (an ADC is never digital zero for long)
};
} // namespace audio::bridge
