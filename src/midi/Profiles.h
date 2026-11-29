// Instrument profiles of MIDI tracks (plan §9.5): data, one row per profile. The engine sends with the profile's wire
// facts (engine/midi_rt/TxProfile: chord size, the bank preamble); the domain applies the defaults on a track-type
// change (domain/MidiTrackOps) and the GUI shows the names (the CC picker, BANK / PROGRAM).
//
//   GenericMidi   NOTE + NOTE2–4, CC1 P3–6 = CC 7 / 1 / 2 / 10, CC2 = CC 71–76, values 0, GM names in the picker
//   ToraizAs1     mono (NOTE alone), CC1 P3–6 = 70 / 71 / 78 / 79 at 64 / 127 / 64 / 127, CC2 = 47 / 54 / 50–53 at
//                 64 / 64 / 0 / 0 / 0 / 0 (the firmware's values; the manual's screenshot shows 0, §17), BANK U1–U5,
//                 F1–F5 → LSB 0–9 (MSB kept, 0 after a type change), PROGRAM P01–P99 → 0–98, bank / program after
//                 NRPN 1030 = 1 (CC99 8, CC98 6, CC6 0, CC38 1)
//
// The AS-1's factory preset names are firmware data and are not part of the code base (the screen shows "P01" …).
#pragma once

#include "engine/midi_rt/TxTrack.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace midi
{
struct CcName
{
    std::uint8_t cc;
    std::string_view name;
};

struct CcDefault
{
    std::uint8_t cc, value;
};

struct InstrumentProfile
{
    std::string_view name;
    const engine::midi_rt::TxProfile* tx;
    bool note2to4 = true;
    int bankCount = 128;                            // BANK LSB choices (AS-1: 10)
    int programCount = 128;                         // PROGRAM choices (AS-1: 99)
    std::array<CcDefault, 4> cc1 {};                // CC1 P3–6 (P1 / P2 are pitch bend and aftertouch)
    std::array<CcDefault, base::kKnobs> cc2 {};     // CC2 P1–6
    std::span<const CcName> ccNames {};             // the CC picker
};

const InstrumentProfile& genericMidi() noexcept;
const InstrumentProfile& toraizAs1() noexcept;

// The picker's caption of a CC: "MIDI CC #3 (Arpeggiator / Sequencer BPM)", or "MIDI CC #3" without a name. Writes
// at most size − 1 characters and a NUL; returns the length of the whole caption.
int ccCaption(const InstrumentProfile& p, int cc, char* buffer, int size) noexcept;
std::string_view ccName(const InstrumentProfile& p, int cc) noexcept; // empty = none

// AS-1 BANK / PROGRAM names: bank LSB 0–4 = U1–U5, 5–9 = F1–F5; program 0–98 = P01–P99.
int as1BankName(int lsb, char* buffer, int size) noexcept;
int as1ProgramName(int program, char* buffer, int size) noexcept;

// The profile's defaults on a track's transmit values (a track-type change: NOTE2–4 cleared, bank / program 0).
engine::midi_rt::TxTrack defaultsFor(const InstrumentProfile& p) noexcept;
} // namespace midi
