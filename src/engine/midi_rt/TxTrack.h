// What a MIDI / AS-1 track transmits (plan §9.5, Appendix A.4): the MidiTrackData values of one [scene][track] as
// the MIDI stage holds them (SceneImage → Engine::installScene, live edits → ParamApply), and the wire facts of the
// instrument profile (the profile's names and defaults for the UI are in midi/Profiles, which checks them against
// these).
#pragma once

#include "base/Limits.h"
#include "params/Params.h"

#include <array>
#include <cstdint>

namespace model
{
struct MidiTrack;
}

namespace engine::midi_rt
{
inline constexpr int kCcSlots = 4 + base::kKnobs; // CC1 P3–6, then CC2 P1–6

struct TxTrack
{
    std::array<std::int16_t, base::kMidiNotesPerStep> notes {60, 0, 0, 0}; // NOTE 0–119, NOTE2–4 −127…127 (0 OFF)
    std::uint8_t velocity = 100; // 0 = OFF (the pad / step velocity)
    float length = 1.0f;         // steps, 0.25–64
    std::int16_t pitchBend = 0;  // −8192…8191
    std::uint8_t aftertouch = 0;
    bool pitchBendActive = false, aftertouchActive = false;
    bool cc1Bypass = false, cc2Bypass = false;
    std::array<std::uint8_t, kCcSlots> ccNumber {7, 1, 2, 10, 71, 72, 73, 74, 75, 76};
    std::array<std::uint8_t, kCcSlots> ccValue {};
    std::array<bool, kCcSlots> ccActive {};
    std::uint8_t bankMsb = 0, bankLsb = 0, program = 0; // always sent (no OFF, A.4)
};

// The model's values (SceneImage build: message thread / worker).
TxTrack txTrackOf(const model::MidiTrack& m) noexcept;
// A live parameter edit; false = not a MIDI track transmit parameter.
bool applyTxParam(TxTrack& t, params::ParamId id, float value) noexcept;

// The wire facts of an instrument profile (plan §9.5).
struct TxProfile
{
    int maxNotes = base::kMidiNotesPerStep; // AS-1: 1 (mono: NOTE2–4 never sent)
    int numPreamble = 0;                     // CC messages before BANK / PROGRAM (AS-1: NRPN 1030 = 1)
    std::array<std::array<std::uint8_t, 2>, 4> preamble {};
};

inline constexpr TxProfile kGenericTx {};
// TORAIZ AS-1: NRPN 1030 = 1 (CC99 = 8, CC98 = 6, CC6 = 0, CC38 = 1) before bank / program (FW MidiBankPrgOutputProc).
inline constexpr TxProfile kAs1Tx {1, 4, {{{99, 8}, {98, 6}, {6, 0}, {38, 1}}}};
} // namespace engine::midi_rt
