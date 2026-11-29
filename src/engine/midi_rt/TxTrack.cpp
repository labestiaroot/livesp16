#include "engine/midi_rt/TxTrack.h"

#include "model/Track.h"

#include <cmath>

namespace engine::midi_rt
{
namespace
{
template <class T> T clampTo(double v, int lo, int hi) noexcept
{
    if (! std::isfinite(v))
        return static_cast<T>(lo);
    const long r = std::lround(v);
    return static_cast<T>(r < lo ? lo : (r > hi ? hi : r));
}
float clampLength(double v) noexcept
{
    return ! std::isfinite(v) ? 1.0f : static_cast<float>(v < 0.25 ? 0.25 : (v > 64.0 ? 64.0 : v));
}
constexpr int kNoteMax = 119, kValueMax = 127, kBendMin = -8192, kBendMax = 8191;
} // namespace

TxTrack txTrackOf(const model::MidiTrack& m) noexcept
{
    TxTrack t;
    t.notes[0] = clampTo<std::int16_t>(m.notes[0], 0, kNoteMax);
    for (std::size_t i = 1; i < t.notes.size(); ++i)
        t.notes[i] = clampTo<std::int16_t>(m.notes[i], -kValueMax, kValueMax);
    t.velocity = clampTo<std::uint8_t>(m.velocity, 0, kValueMax);
    t.length = clampLength(m.length);
    t.pitchBend = clampTo<std::int16_t>(m.pitchBend, kBendMin, kBendMax);
    t.pitchBendActive = m.pitchBendActive;
    t.aftertouch = clampTo<std::uint8_t>(m.aftertouch, 0, kValueMax);
    t.aftertouchActive = m.aftertouchActive;
    t.cc1Bypass = m.cc1Bypass;
    t.cc2Bypass = m.cc2Bypass;
    for (std::size_t i = 0; i < m.cc1.size(); ++i)
    {
        t.ccNumber[i] = clampTo<std::uint8_t>(m.cc1[i].cc, 0, kValueMax);
        t.ccValue[i] = clampTo<std::uint8_t>(m.cc1[i].value, 0, kValueMax);
        t.ccActive[i] = m.cc1[i].active;
    }
    for (std::size_t i = 0; i < m.cc2.size(); ++i)
    {
        const std::size_t s = m.cc1.size() + i;
        t.ccNumber[s] = clampTo<std::uint8_t>(m.cc2[i].cc, 0, kValueMax);
        t.ccValue[s] = clampTo<std::uint8_t>(m.cc2[i].value, 0, kValueMax);
        t.ccActive[s] = m.cc2[i].active;
    }
    t.bankMsb = clampTo<std::uint8_t>(m.bankMsb, 0, kValueMax);
    t.bankLsb = clampTo<std::uint8_t>(m.bankLsb, 0, kValueMax);
    t.program = clampTo<std::uint8_t>(m.program, 0, kValueMax);
    return t;
}

bool applyTxParam(TxTrack& t, params::ParamId id, float value) noexcept
{
    using params::ParamId;
    const double v = static_cast<double>(value);
    const bool on = value >= 0.5f;
    // CC1 P3–6 → slots 0–3, CC2 P1–6 → slots 4–9: value, CC number, ACTIVE.
    const auto cc = [&](int slot, int what) noexcept
    {
        const auto s = static_cast<std::size_t>(slot);
        if (what == 0)
            t.ccValue[s] = clampTo<std::uint8_t>(v, 0, kValueMax);
        else if (what == 1)
            t.ccNumber[s] = clampTo<std::uint8_t>(v, 0, kValueMax);
        else
            t.ccActive[s] = on;
        return true;
    };
    switch (id)
    {
        case ParamId::MidiNote: t.notes[0] = clampTo<std::int16_t>(v, 0, kNoteMax); return true;
        case ParamId::MidiNote2: t.notes[1] = clampTo<std::int16_t>(v, -kValueMax, kValueMax); return true;
        case ParamId::MidiNote3: t.notes[2] = clampTo<std::int16_t>(v, -kValueMax, kValueMax); return true;
        case ParamId::MidiNote4: t.notes[3] = clampTo<std::int16_t>(v, -kValueMax, kValueMax); return true;
        case ParamId::MidiVelocity: t.velocity = clampTo<std::uint8_t>(v, 0, kValueMax); return true;
        case ParamId::MidiLength: t.length = clampLength(v); return true;
        case ParamId::MidiPitchBend: t.pitchBend = clampTo<std::int16_t>(v, kBendMin, kBendMax); return true;
        case ParamId::MidiPitchBendActive: t.pitchBendActive = on; return true;
        case ParamId::MidiAftertouch: t.aftertouch = clampTo<std::uint8_t>(v, 0, kValueMax); return true;
        case ParamId::MidiAftertouchActive: t.aftertouchActive = on; return true;
        case ParamId::MidiCc1Bypass: t.cc1Bypass = on; return true;
        case ParamId::MidiCc2Bypass: t.cc2Bypass = on; return true;
        case ParamId::MidiBankMsb: t.bankMsb = clampTo<std::uint8_t>(v, 0, kValueMax); return true;
        case ParamId::MidiBankLsb: t.bankLsb = clampTo<std::uint8_t>(v, 0, kValueMax); return true;
        case ParamId::MidiProgram: t.program = clampTo<std::uint8_t>(v, 0, kValueMax); return true;
#define APP_TX_CC(Name, slot)                                                                                          \
    case ParamId::Name##Value: return cc(slot, 0);                                                                     \
    case ParamId::Name##Number: return cc(slot, 1);                                                                    \
    case ParamId::Name##Active: return cc(slot, 2);
            APP_TX_CC(Cc1P3, 0) APP_TX_CC(Cc1P4, 1) APP_TX_CC(Cc1P5, 2) APP_TX_CC(Cc1P6, 3)
            APP_TX_CC(Cc2P1, 4) APP_TX_CC(Cc2P2, 5) APP_TX_CC(Cc2P3, 6) APP_TX_CC(Cc2P4, 7) APP_TX_CC(Cc2P5, 8)
            APP_TX_CC(Cc2P6, 9)
#undef APP_TX_CC
        default: return false;
    }
}
} // namespace engine::midi_rt
