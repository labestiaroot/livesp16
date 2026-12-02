// Pad scales (model/Scales.h, PAD-010…013, PAD-020): the 22 masks in the manual's SET SCALE order, every scale ×
// key shift × window against an independent reference table, root pads, MIDI-track notes, and the catalogue rows
// that edit them (scale.type / scale.key / scale.window and the MIDI-track rows).
#include "model/Scales.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <iterator>
#include <vector>

namespace sc = model::scales;

namespace
{
// The manual's "Selection of scale" No. 1–22 with the usual notes (the manual names the scales only).
const std::vector<int> kNotes[] = {{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}, // Chromatic
                                   {0, 2, 4, 5, 7, 9, 11},                 // Ionian
                                   {0, 2, 3, 5, 7, 9, 10},                 // Dorian
                                   {0, 1, 3, 5, 7, 8, 10},                 // Phrygian
                                   {0, 2, 4, 6, 7, 9, 11},                 // Lydian
                                   {0, 2, 4, 5, 7, 9, 10},                 // Mixolydian
                                   {0, 2, 3, 5, 7, 8, 10},                 // Aeolian
                                   {0, 1, 3, 5, 6, 8, 10},                 // Locrian
                                   {0, 2, 4, 7, 9},                        // Major Pentatonic
                                   {0, 3, 5, 7, 10},                       // Minor Pentatonic
                                   {0, 2, 4, 6, 8, 10},                    // Whole Tone
                                   {0, 2, 3, 5, 6, 8, 9, 11},              // Diminish
                                   {0, 1, 3, 4, 6, 7, 9, 10},              // Combination Diminish
                                   {0, 1, 3, 4, 6, 8, 10},                 // Altered
                                   {0, 2, 3, 4, 7, 9},                     // Major Blues
                                   {0, 3, 5, 6, 7, 10},                    // Minor Blues
                                   {0, 1, 4, 5, 7, 8, 11},                 // Raga Bhairav
                                   {0, 1, 4, 6, 7, 9, 11},                 // Raga Gamanasrama
                                   {0, 1, 3, 6, 7, 8, 11},                 // Raga Todi
                                   {0, 2, 3, 5, 7, 9, 11},                 // Hawaiian
                                   {0, 4, 5, 7, 11},                       // Ryukyu
                                   {0, 1, 5, 7, 8}};                       // Japanese Miyakobushi

// Independent reference: the scale's semitones laid out over enough octaves both ways, degree 0 = root.
int reference(int scale, int pad, int keyShift, int window)
{
    const auto& iv = kNotes[scale];
    std::vector<int> below, above;
    for (int oct = 0; oct < 12; ++oct)
        for (const int i : iv)
            above.push_back(oct * 12 + i);
    for (int oct = 1; oct < 13; ++oct)
        for (auto it = iv.rbegin(); it != iv.rend(); ++it)
            below.push_back(-oct * 12 + *it); // degree −1, −2, …
    const int d = pad + window;
    const int semis = d >= 0 ? above[static_cast<std::size_t>(d)] : below[static_cast<std::size_t>(-d - 1)];
    return semis + keyShift;
}
} // namespace

TEST_CASE("scales: the 22 masks are the manual's SET SCALE list, Chromatic first (PAD-010)", "[scales]")
{
    REQUIRE(std::size(kNotes) == static_cast<std::size_t>(sc::kScales));
    for (int s = 0; s < sc::kScales; ++s)
    {
        std::uint16_t mask = 0;
        for (const int n : kNotes[s])
            mask = static_cast<std::uint16_t>(mask | 1u << n);
        INFO("scale " << s);
        CHECK(sc::scaleMask(s) == mask);
        CHECK(sc::degreeCount(mask) == static_cast<int>(kNotes[s].size()));
    }
    CHECK(sc::kScaleMasks[0] == 0xFFF);
    CHECK(sc::scaleMask(99) == 0xFFF);
    CHECK(sc::scaleMask(-1) == 0xFFF);
}

TEST_CASE("scales: the catalogue rows cover the scales, key shift and AREA ranges", "[scales][params]")
{
    using params::ParamId;
    for (const auto id : {ParamId::ScaleType, ParamId::MidiScaleType})
    {
        const auto& s = params::spec(id);
        CHECK(s.minValue == 0.0);
        CHECK(s.maxValue == static_cast<double>(sc::kScales - 1));
        CHECK(s.enumLabels.size() == static_cast<std::size_t>(sc::kScales));
        CHECK(s.enumLabels[0] == "CHROMATIC");
    }
    CHECK(params::spec(ParamId::ScaleKey).minValue == static_cast<double>(sc::kMinKeyShift));
    CHECK(params::spec(ParamId::ScaleKey).maxValue == static_cast<double>(sc::kMaxKeyShift));
    for (const auto id : {ParamId::ScaleWindow, ParamId::MidiScaleArea})
    {
        CHECK(params::spec(id).minValue == static_cast<double>(sc::kMinWindow));
        CHECK(params::spec(id).maxValue == static_cast<double>(sc::kMaxWindow));
    }
}

TEST_CASE("scales: every scale × key shift × window matches the reference table (PAD-011…013)", "[scales]")
{
    int cases = 0;
    for (int s = 0; s < sc::kScales; ++s)
        for (int k = sc::kMinKeyShift; k <= sc::kMaxKeyShift; ++k)
            for (int w = sc::kMinWindow; w <= sc::kMaxWindow; ++w)
            {
                const auto table = sc::padTable(sc::scaleMask(s), k, w);
                for (int pad = 0; pad < sc::kPads; ++pad, ++cases)
                {
                    const int want = reference(s, pad, k, w);
                    if (sc::padSemitones(pad, sc::scaleMask(s), k, w) != want || table[static_cast<std::size_t>(pad)] != want)
                    {
                        INFO("scale " << s << " key " << k << " window " << w << " pad " << pad);
                        CHECK(sc::padSemitones(pad, sc::scaleMask(s), k, w) == want);
                        CHECK(table[static_cast<std::size_t>(pad)] == want);
                    }
                }
            }
    CHECK(cases == sc::kScales * 25 * (sc::kMaxWindow - sc::kMinWindow + 1) * sc::kPads);
    // Pad 1 (bottom-left) is the root = the sample's pitch; chromatic rises a semitone per pad.
    for (int pad = 0; pad < sc::kPads; ++pad)
        CHECK(sc::padSemitones(pad, sc::kScaleMasks[0], 0, 0) == pad);
    CHECK(sc::padSemitones(7, sc::kScaleMasks[1], 0, 0) == 12); // major: pad 8 = the octave
    CHECK(sc::padSemitones(0, sc::kScaleMasks[1], 3, 0) == 3);  // key shift moves the root
    CHECK(sc::padSemitones(0, sc::kScaleMasks[0], 0, 1) == 1); // AREA +1: one degree up
    CHECK(sc::padSemitones(0, sc::kScaleMasks[1], 0, -12) == -20); // the stock's −12 on a major scale: 12 degrees down
    CHECK(sc::padSemitones(sc::kPads - 1, sc::kScaleMasks[0], 0, -16) == -1);
    // Out-of-range inputs are clamped, never undefined.
    CHECK(sc::padSemitones(99, sc::kScaleMasks[0], 99, 99) == sc::padSemitones(sc::kPads - 1, sc::kScaleMasks[0], 12, sc::kMaxWindow));
}

TEST_CASE("scales: root pads and MIDI-track notes (PAD-013, PAD-020)", "[scales]")
{
    CHECK(sc::isRootPad(0, sc::kScaleMasks[1], 0));
    CHECK(sc::isRootPad(7, sc::kScaleMasks[1], 0));
    CHECK(sc::isRootPad(14, sc::kScaleMasks[1], 0));
    CHECK_FALSE(sc::isRootPad(1, sc::kScaleMasks[1], 0));
    CHECK(sc::isRootPad(0, sc::kScaleMasks[0], 0));
    CHECK(sc::isRootPad(12, sc::kScaleMasks[0], 0));
    CHECK(sc::isRootPad(8, sc::kScaleMasks[0], 4)); // degree 12
    CHECK(sc::isRootPad(12, sc::kScaleMasks[0], -12)); // the stock's AREA −12: pads 1 and 13 are roots
    CHECK(sc::isRootPad(0, sc::kScaleMasks[0], -12));
    for (int s = 0; s < sc::kScales; ++s)
        for (int w = sc::kMinWindow; w <= sc::kMaxWindow; ++w)
            for (int pad = 0; pad < sc::kPads; ++pad)
            {
                const int want = reference(s, pad, 0, w) + 60;
                CHECK(sc::midiPadNote(pad, sc::scaleMask(s), 60, w) == (want < 0 ? 0 : (want > 127 ? 127 : want)));
            }
    CHECK(sc::midiPadNote(sc::kPads - 1, sc::kScaleMasks[0], 127, sc::kMaxWindow) == 127);
    CHECK(sc::midiPadNote(0, sc::kScaleMasks[0], 0, sc::kMinWindow) == 0);
}

TEST_CASE("scales: degreeOf inverts degreeSemitones; a note outside the scale has no degree", "[scales]")
{
    for (int s = 0; s < sc::kScales; ++s)
    {
        const auto mask = sc::scaleMask(s);
        for (int d = -40; d <= 40; ++d)
            CHECK(sc::degreeOf(sc::degreeSemitones(d, mask), mask) == d);
        for (int semis = -30; semis <= 30; ++semis)
        {
            const int r = ((semis % 12) + 12) % 12;
            CHECK((sc::degreeOf(semis, mask) == sc::kNoDegree) == (((mask >> r) & 1u) == 0));
        }
    }
}
