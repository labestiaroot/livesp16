// How a secondary (USB) device is opened (plan §8.2): rate first, then what the device offers at that rate.
//
//   rate      the first of 44.1 (ratio ≈ 1 against the 44.1 kHz master) > 88.2 > 48 > 96 kHz the device offers;
//             176.4 / 192 kHz only when asked for (a USB interface's high-rate altsetting often has fewer channels —
//             the AudioFuse: 18 in at 44.1, 10 at 176.4/192 — and costs a 4:1 converter).
//   channels  everything the device has at that rate (RateLayout: channel counts are per altsetting).
//   format    F32 > S32 > S24 > S24_3LE > S16 among those offered at that rate (the ALSA backend negotiates the same
//             order, rate before format).
//   period    128 frames × 4 periods on the device side (independent of the master's BUFFER SIZE).
//
// One attempt opens one rate (the device manager waits 4 s between reconfigurations of the same device — the
// AudioFuse rule); `excludeRate` skips a rate that failed on the previous attempt. Message thread, plain logic.
#pragma once

#include "hal/Audio.h"

#include <optional>

namespace audio
{
struct EndpointPolicy
{
    bool allowHighRates = false; // 176.4 / 192 kHz
    double excludeRate = 0.0;    // a rate that failed on the previous attempt (0 = none)
    int periodFrames = 128;
    int periods = 4;
    int maxInputs = -1, maxOutputs = -1; // −1 = all at the chosen rate
};

struct Endpoint
{
    hal::AudioRequest request;
    hal::SampleFormat format = hal::SampleFormat::S24_3LE; // the preferred one the device offers at that rate
    int inputChannels = 0, outputChannels = 0;
};

// The rate preference of plan §8.2, best first.
inline constexpr double kSecondaryRates[] = {44100.0, 88200.0, 48000.0, 96000.0, 176400.0, 192000.0};

// The endpoint to open for `device`, or nothing if it offers no usable rate.
std::optional<Endpoint> chooseEndpoint(const hal::AudioDeviceInfo& device, const EndpointPolicy& policy = {});

// The preferred sample format of `formats` (F32 > S32 > S24 > S24_3LE > S16); S16 when empty.
hal::SampleFormat preferredFormat(const std::vector<hal::SampleFormat>& formats) noexcept;
} // namespace audio
