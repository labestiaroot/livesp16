// The 0–127 fader index in dB, for drawing (v1 core::GainLaw::decibels; the engine's law is dsp/GainLaw.h, which the
// GUI may not include): 0 silence, 1–9 linear in dB from −54 to −41, 10–100 (i/100)², 101–127 2^(ln(i/100)/ln 1.27).
// −120 for silence (the meters' floor).
#pragma once

#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Meter.h"

#include <cmath>

namespace gui::screens
{
inline float volumeDb(float index) noexcept
{
    const long i = std::lround(index);
    if (i <= 0)
        return -120.0f;
    double g;
    if (i < 10)
        g = std::pow(10.0, (-54.0 + static_cast<double>(i - 1) * (13.0 / 8.0)) / 20.0);
    else if (i <= 100)
        g = (static_cast<double>(i) / 100.0) * (static_cast<double>(i) / 100.0);
    else
        g = std::exp2(std::log(static_cast<double>(i > 127 ? 127 : i) / 100.0) / std::log(1.27));
    return static_cast<float>(20.0 * std::log10(g));
}

// The 0–127 fader index whose marker sits nearest y on a ChannelStrip meter (MIXER, OUTPUT SETTING touch fader). The
// strip's scale reaches volumeDb(127), so the top of the meter is 127.
inline int volumeIndexAtY(float y) noexcept
{
    int best = 100;
    float bestD = 1e9f;
    for (int i = 0; i <= 127; ++i)
    {
        const float d = std::fabs(meterY(volumeDb(static_cast<float>(i)), ChannelStrip::kMeterTop,
                                         ChannelStrip::kMeterBottom, ChannelStrip::kMeterTopDb) -
                                  y);
        if (d < bestD)
        {
            bestD = d;
            best = i;
        }
    }
    return best;
}
} // namespace gui::screens
