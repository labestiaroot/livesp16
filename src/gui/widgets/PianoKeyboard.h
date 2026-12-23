// PianoKeyboard (07-ui-design/screens/midi-track.md, UID-800…811; 03-ui/screens.md MIDI NOTE /
// CC1 / CC2).
//   PianoKeyboard: two octave bands (16 / 648, 152, 616 × 32, caption C4 / C5) over 14 white keys 84 × 296 on an 88
//   pitch and their black keys 52 × 184 (`surface-3`); NOTE in the track colour, NOTE2–4 at 60 % with an index badge;
//   the focused key ring; below, the overview keyboard C0–B9 (70 white keys 16 lpx, `text-1` 85 %, the NOTE key in the
//   track colour) with the shown two octaves framed 2 lpx `text-1` and ‹ ›. Static drawing over a model: the static
//   layer is the same every frame (the renderer's damage diff skips it); only highlights change (≤ 0.2 ms).
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Widget.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui
{
struct PianoKeyboardModel
{
    int firstOctave = 4;              // the left band's octave (C0 = MIDI 0, C5 = 60, as the catalogue formats)
    std::array<int, 4> notes {60, -1, -1, -1}; // NOTE, NOTE2–4 (absolute MIDI notes, −1 = OFF)
    int focusedNote = -1;             // the key with the focus ring (−1 = none)
    std::uint32_t colour = 0;         // the track colour
    bool locked = false;              // a held step locks the note: mod outline on the NOTE key
};

class PianoKeyboard
{
public:
    // The overview sits 14 above the content bottom; the white keys reach down to 36 above its keys (both follow the
    // content box, so a shorter knob strip gives the keys the room).
    static constexpr float kKeyY = 192, kOverviewKeysY = layout::contentBottom - 84;
    static constexpr RectF kKeys {16, layout::contentTop, 1248, kOverviewKeysY - 36 - layout::contentTop},
        kOverview {80, kOverviewKeysY - 6, 1120, 76};
    static void draw(DrawList&, const UiContext&, const PianoKeyboardModel&);
    // The MIDI note of a white or black key at canvas (x, y) in the two bands, −1 = none.
    static int noteAt(const PianoKeyboardModel&, float x, float y) noexcept;
    // True when canvas (x, y) lies inside the bottom C0–B9 octave overview bar (including ‹ › gutters).
    static bool inOverview(float x, float y) noexcept;
    // Maps canvas x along the bottom overview bar to the left-band firstOctave (0–8).
    static int octaveForOverviewX(float x) noexcept;
    // Formats a MIDI note number (0–127) as "C5", "F#4", etc. into buf.
    static void formatNote(int note, char* buf, std::size_t cap) noexcept;
    // The x of a white key's left edge (band key index 0–13), for tests.
    static float whiteX(int index) noexcept
    {
        const int band = index / 7;
        const int key = index % 7;
        return 16.0f + 632.0f * static_cast<float>(band) + 88.0f * static_cast<float>(key) + 2.0f;
    }
};

} // namespace gui
