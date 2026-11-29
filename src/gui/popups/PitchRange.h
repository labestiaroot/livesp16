// TOUCH STRIP SETTING (PITCH RANGE) (v1 ui/screens/touchstrip/PitchRange.h): the ±N semitone choices of the strip's
// PITCH BEND range (M p.15; model RibbonSettings pitchTopCents / pitchBottomCents). The range is not a catalogue
// parameter: the popup reads and writes the ParamSource's ribbon.pitchTop / ribbon.pitchBottom (the UTILITY settings
// table) when it knows them; otherwise it reads the view "touchStrip.pitchRange" (null = the default ±200 cents) and a
// choice is the command "ribbon.pitchRange" (a = bottom cents, b = top cents).
#pragma once

#include <cstddef>
#include <string_view>

namespace gui::popups
{
inline constexpr std::string_view kPitchRangePopup = "utility.touchStrip.pitchRange";

struct PitchRangeView
{
    int topCents = 200, bottomCents = -200;
};

// The choice index of a range (−1 = not one of the ±N semitone choices).
int pitchRangeIndex(const PitchRangeView&) noexcept;
// The UTILITY row's value text ("2 Bipolar Semitones", or "−150 / +200 cents"); returns the length.
int pitchRangeText(const PitchRangeView&, char* out, std::size_t size) noexcept;
} // namespace gui::popups
