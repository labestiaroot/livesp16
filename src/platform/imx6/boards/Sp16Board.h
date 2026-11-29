// The TORAIZ SP-16 board profile (plan §13.1, decision D6): constexpr data — the logical ports the unit has, its
// codec topology (which PCM and which TDM slots carry each port), the analog filter loop and the screen.
//
// Audio (one 44.1 kHz domain, 22.5792 MHz; sp16-emulator docs/audio-jack-map.md, v1 MIX-032):
//   hw:ak4458audio,0  AUD4 TDM, 16 channels S16_LE in 8 two-channel DAC slots where only the even channel carries
//                     audio: MAIN = 12/14 (grade O, observed), OUT 3-4 = 8/10, OUT 5-6 = 4/6 (grade I, inferred),
//                     OUT 7-8 = 0/2; the odd channels are padding written as 0. The setting audio_map corrects the
//                     slots without a rebuild ("out34:8/10,out56:4/6").
//   hw:ak4452audio,0  AUD5 PHONES playback S24_LE (−6 dB fixed gain, F111) + LINE IN capture (AK5386) S24_LE; the
//                     clock master for AUD6.
//   hw:ak4452audio,1  AUD6 the analog filter's send (playback) and return (capture): never snd_pcm_link'ed.
#pragma once

#include "hal/Board.h"

#include <array>

namespace platform::imx6::boards
{
inline constexpr hal::BoardProfile kSp16 {
    "sp16",
    "TORAIZ SP-16",
    hal::bit(hal::OutputPort::Main) | hal::bit(hal::OutputPort::Out34) | hal::bit(hal::OutputPort::Out56) |
        hal::bit(hal::OutputPort::Out78) | hal::bit(hal::OutputPort::Phones) | hal::bit(hal::OutputPort::FilterSend),
    hal::bit(hal::InputPort::LineIn) | hal::bit(hal::InputPort::FilterReturn),
    true,
    800,
    480,
};

inline constexpr const char* kMainPcm = "hw:ak4458audio,0";
inline constexpr const char* kPhonesPcm = "hw:ak4452audio,0"; // PHONES out + LINE IN
inline constexpr const char* kLoopPcm = "hw:ak4452audio,1";   // the analog filter's send / return
inline constexpr int kMainPcmChannels = 16;

// A logical stereo port on the main TDM PCM.
struct TdmSlot
{
    hal::OutputPort port;
    int left, right; // channels of the 16; −1 = not on this PCM
};
using TdmMap = std::array<TdmSlot, 4>;
inline constexpr TdmMap kTdmMap {{{hal::OutputPort::Main, 12, 14},
                                  {hal::OutputPort::Out34, 8, 10},
                                  {hal::OutputPort::Out56, 4, 6},
                                  {hal::OutputPort::Out78, 0, 2}}};
} // namespace platform::imx6::boards
