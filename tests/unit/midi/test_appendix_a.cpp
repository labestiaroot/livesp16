// Appendix A contract tests (plan Appendix A, P8 exit criterion): one test case per row of the normative tables, named
// after the row. A.1 rows whose storage is the model's (project / machine settings) check the model's default and
// the engine's behaviour for the setting; A.2 rows check the routing of midi/Merge; A.3 / A.4 drive the engine.
#include "MidiRig.h"
#include "base/rt/RealtimeContract.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/ParamApply.h"
#include "midi/Merge.h"
#include "midi/Profiles.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <cmath>

using engine::midi_rt::Enable;
using engine::midi_rt::SyncSource;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
using model::TrackType;
using miditest::Rig;

namespace
{
constexpr double kRate = base::kEngineRate;
constexpr int kBlock = engine::kBlockFrames;

std::vector<miditest::Heard> ons(const Rig& r, int track)
{
    std::vector<miditest::Heard> v;
    for (const auto& h : r.heard(track))
        if (h.e.kind == NoteKind::On && h.e.source == NoteSource::Midi)
            v.push_back(h);
    return v;
}
int countMidiOns(const Rig& r)
{
    int n = 0;
    for (const auto& h : r.notes)
        n += h.e.kind == NoteKind::On && h.e.source == NoteSource::Midi ? 1 : 0;
    return n;
}
std::vector<engine::EngineEvent> paramEvents(Rig& r, params::ParamId id)
{
    std::vector<engine::EngineEvent> v;
    for (const auto& e : r.events(engine::EngineEvent::Kind::MidiParam))
        if (e.value == static_cast<int>(id))
            v.push_back(e);
    return v;
}
// A MIDI track on `track` (type MIDI, transmit values `tx` in scene 0).
void midiTrack(Rig& r, int track, const engine::midi_rt::TxTrack& tx = {}, TrackType type = TrackType::Midi)
{
    r.setType(track, type);
    r.midi().setTrack(0, track, tx);
}
void cc(Rig& r, int ch, int number, int value, int port = 0)
{
    r.in(r.frame() + 1, {static_cast<std::uint8_t>(0xB0 | ch), static_cast<std::uint8_t>(number),
                         static_cast<std::uint8_t>(value)},
         port);
}
void noteIn(Rig& r, int ch, int key, int vel = 100, int port = 0, int at = 1)
{
    r.in(r.frame() + at, {static_cast<std::uint8_t>((vel > 0 ? 0x90 : 0x80) | ch), static_cast<std::uint8_t>(key),
                          static_cast<std::uint8_t>(vel)},
         port);
}
void rt(Rig& r, std::uint8_t b, int port = 0) { r.in(r.frame() + 1, {b}, port); }
// The sent CCs of port 0 other than bank select (CC0 / CC32 go out with the bank / program).
std::vector<miditest::Sent> ccsSent(const Rig& r)
{
    std::vector<miditest::Sent> v;
    for (const auto& s : r.sent(0xB0))
        if (s.bytes[1] != 0 && s.bytes[1] != 32)
            v.push_back(s);
    return v;
}
} // namespace

// ============================================================================ A.1 Setting scope

TEST_CASE("A.1 MIDI IN: CLOCK, START/STOP/CONTINUE, NOTE/CC, SONG POSITION enable / disable")
{
    const model::MidiSettings defaults {};
    CHECK(defaults.input.clock);
    CHECK(defaults.input.startStop);
    CHECK(defaults.input.noteCc);
    CHECK(defaults.input.songPosition);
    {
        Rig r; // NOTE/CC off: notes and CCs are not received
        r.midi().setEnable(false, Enable::NoteCc, false);
        noteIn(r, 0, 0);
        cc(r, 0, 7, 10);
        r.blocks(2);
        CHECK(countMidiOns(r) == 0);
        CHECK(paramEvents(r, params::ParamId::TrackVolume).empty());
    }
    {
        Rig r; // CLOCK off: the DIN clock is not followed
        r.midi().setSyncSource(SyncSource::DinMidi);
        r.midi().setEnable(false, Enable::Clock, false);
        r.blocks(1);
        CHECK_FALSE(r.midi().following());
        rt(r, 0xF8);
        r.blocks(2);
        CHECK(r.midi().stats().ticksIn == 0);
    }
    {
        Rig r; // START/STOP/CONTINUE off: FA is ignored
        r.midi().setEnable(false, Enable::StartStop, false);
        rt(r, 0xFA);
        r.blocks(3);
        CHECK_FALSE(r.e->transport().playing());
    }
    {
        Rig r; // SONG POSITION off: F2 is ignored
        r.midi().setEnable(false, Enable::SongPosition, false);
        r.in(r.frame() + 1, {0xF2, 16, 0});
        r.blocks(3);
        CHECK(r.e->transport().ppq() == 0.0);
    }
}

TEST_CASE("A.1 MIDI IN CHANNEL MAPPING: per track OFF / CH1-16, several tracks per channel")
{
    const model::MidiSettings defaults {};
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(defaults.input.channels[static_cast<std::size_t>(t)] == t + 1);
    Rig r;
    r.midi().setInChannel(3, 1); // tracks 1 and 4 on CH1
    r.midi().setInChannel(1, 0); // track 2 OFF
    noteIn(r, 0, 60);
    noteIn(r, 1, 60); // CH2: track 2 is OFF
    r.blocks(2);
    CHECK(ons(r, 0).size() == 1);
    CHECK(ons(r, 3).size() == 1);
    CHECK(ons(r, 1).empty());
    CHECK(countMidiOns(r) == 2);
}

TEST_CASE("A.1 CHANNEL MAPPING RESET (IN / OUT): track n -> CH n")
{
    Rig r;
    for (int t = 0; t < base::kTracks; ++t)
    {
        CHECK(r.midi().inChannel(t) == t + 1);
        CHECK(r.midi().outChannel(t) == t + 1);
    }
    r.midi().setInChannel(5, 9);
    r.midi().setOutChannel(5, 9);
    const model::MidiSettings reset {}; // the reset writes the defaults; the engine takes them like any mapping
    for (int t = 0; t < base::kTracks; ++t)
    {
        r.midi().setInChannel(t, reset.input.channels[static_cast<std::size_t>(t)]);
        r.midi().setOutChannel(t, reset.output.channels[static_cast<std::size_t>(t)]);
    }
    CHECK(r.midi().inChannel(5) == 6);
    CHECK(r.midi().outChannel(5) == 6);
}

TEST_CASE("A.1 MIDI OUT enables: CLOCK, START/STOP/CONTINUE, NOTE/CC, SONG POSITION")
{
    const model::MidiSettings defaults {};
    CHECK(defaults.output.clock);
    CHECK(defaults.output.noteCc);
    {
        Rig r;
        midiTrack(r, 0);
        r.midi().setEnable(true, Enable::NoteCc, false);
        r.press(0);
        r.blocks(2);
        CHECK(r.sent(0x90).empty());
    }
    {
        Rig r;
        r.midi().setEnable(true, Enable::Clock, false);
        r.midi().setEnable(true, Enable::StartStop, false);
        r.play();
        r.blocks(200);
        CHECK(r.sent(0xF8).empty());
        CHECK(r.sent(0xFA).empty());
    }
    {
        Rig r;
        r.midi().setEnable(true, Enable::SongPosition, false);
        r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Locate, 4.0});
        r.blocks(2);
        CHECK(r.sent(0xF2).empty());
        r.midi().setEnable(true, Enable::SongPosition, true);
        r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Locate, 8.0});
        r.blocks(2);
        CHECK(r.sent(0xF2).size() == 1);
    }
}

TEST_CASE("A.1 MIDI OUT channel per track: CH1-16 (TRACK MENU > SELECT CH)")
{
    Rig r;
    midiTrack(r, 2);
    r.midi().setOutChannel(2, 10);
    r.press(2);
    r.blocks(1);
    const auto on = r.sent(0x90);
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[0] == 0x99);
    r.midi().setOutChannel(2, 0); // no OFF: clamped to CH1
    CHECK(r.midi().outChannel(2) == 1);
}

TEST_CASE("A.1 SYNC SOURCE SELECT: INTERNAL / PRO DJ LINK / DIN MIDI / USB MIDI")
{
    Rig r;
    r.blocks(1);
    CHECK_FALSE(r.midi().following()); // INTERNAL: F8 is not followed
    rt(r, 0xF8);
    r.blocks(2);
    CHECK(r.midi().stats().ticksIn == 0);
    r.midi().setSyncSource(SyncSource::DinMidi);
    r.blocks(1);
    CHECK(r.midi().following());
    CHECK(r.midi().syncPort() == 0);
    rt(r, 0xF8, 1); // USB port: not the sync source
    rt(r, 0xF8, 0);
    r.blocks(2);
    CHECK(r.midi().stats().ticksIn == 1);
    r.midi().setSyncSource(SyncSource::UsbMidi);
    r.blocks(1);
    CHECK(r.midi().syncPort() == 1);
    rt(r, 0xF8, 1);
    r.blocks(2);
    CHECK(r.midi().stats().ticksIn == 2);
    CHECK(r.midi().follower().ticks() == 1); // the follower starts over on a source change
    r.midi().setSyncSource(SyncSource::ProDjLink);
    r.blocks(1);
    CHECK_FALSE(r.midi().following());
    CHECK(r.midi().followingGrid());
}

TEST_CASE("A.1 MIDI OUT MODE (DIN): OUT / OUT+MIDI IN / OUT+USB IN / THRU (MIDI IN) / THRU (USB IN)")
{
    using midi::DinOutMode;
    // The unit's output reaches the engine's unit ports only (setUnitOutPorts from route()).
    for (const auto mode : {DinOutMode::Out, DinOutMode::OutMidiIn, DinOutMode::OutUsbIn, DinOutMode::ThruMidiIn,
                            DinOutMode::ThruUsbIn})
    {
        const auto routing = midi::route(mode, midi::UsbOutMode::Out, 0, 1, true);
        Rig r;
        r.midi().setUnitOutPorts(routing.unitOut);
        midiTrack(r, 0);
        r.press(0);
        r.blocks(1);
        const bool thru = mode == DinOutMode::ThruMidiIn || mode == DinOutMode::ThruUsbIn;
        CHECK(r.sent(0x90, 0).size() == (thru ? 0u : 1u));
        CHECK(r.sent(0x90, 1).size() == 1);
    }
}

TEST_CASE("A.1 MIDI OUT MODE (USB): OUT / OUT+MIDI IN")
{
    for (const auto mode : {midi::UsbOutMode::Out, midi::UsbOutMode::OutMidiIn})
    {
        const auto routing = midi::route(midi::DinOutMode::Out, mode, 0, 1, true);
        CHECK((routing.unitOut & 2u) != 0);
        CHECK(routing.from[1] == (mode == midi::UsbOutMode::OutMidiIn ? 1u : 0u));
    }
}

TEST_CASE("A.1 PRO DJ LINK SYNC SETTING: BPM / BEAT / BAR SYNC")
{
    using engine::midi_rt::BeatGrid;
    const double nsPerFrame = 1.0e9 / kRate;
    for (const auto mode : {BeatGrid::Bpm, BeatGrid::Beat, BeatGrid::Bar})
    {
        Rig r;
        r.midi().setSyncSource(SyncSource::ProDjLink);
        r.play(120.0);
        r.blocks(10);
        // The master: 128 BPM, a beat at frame 20,000 that is beat 3 of its bar.
        const double beatFrame = 20000.0;
        BeatGrid g;
        g.valid = true;
        g.beatNs = static_cast<std::int64_t>(beatFrame * nsPerFrame);
        g.beatInBar = 3;
        g.bpm = 128.0;
        g.mode = mode;
        r.midi().setBeatGrid(g);
        r.blocks(static_cast<int>(2.0 * kRate / kBlock));
        INFO("mode " << static_cast<int>(mode));
        CHECK(std::fabs(r.e->transport().effectiveBpm() - 128.0) < 0.5);
        const double F = static_cast<double>(r.frame());
        const double master = 2.0 + (F - beatFrame) * 128.0 / (60.0 * kRate); // quarters since bar start
        const double ppq = r.e->transport().ppq();
        const auto off = [](double a, double period) { return std::fabs(std::remainder(a, period)); };
        if (mode == BeatGrid::Bpm)
            CHECK(off(ppq - master, 1.0) > 0.01); // tempo only: the phase is where it was
        else if (mode == BeatGrid::Beat)
            CHECK(off(ppq - master, 1.0) < 0.002);
        else
            CHECK(off(ppq - master, 4.0) < 0.002);
    }
}

TEST_CASE("A.1 MASTER PLAYER 1-4 / AUTO; RESET (nudge)")
{
    // NUDGE while following is a persistent phase offset; RESET clears it (the master player choice is sync/'s,
    // tests/unit/sync).
    using engine::midi_rt::BeatGrid;
    Rig r;
    r.midi().setSyncSource(SyncSource::ProDjLink);
    r.play(120.0);
    BeatGrid g;
    g.valid = true;
    g.beatNs = 0;
    g.bpm = 120.0;
    g.mode = BeatGrid::Beat;
    r.midi().setBeatGrid(g);
    r.blocks(200);
    const auto phase = [&] { return std::remainder(r.e->transport().ppq() - static_cast<double>(r.frame()) * 2.0 / kRate, 1.0); };
    CHECK(std::fabs(phase()) < 0.002);
    r.e->transport().setNudge(1);
    r.blocks(100);
    r.e->transport().setNudge(0);
    CHECK(r.midi().nudgeOffset() > 0.005); // 100 blocks at +3 %: 0.0087 quarters
    r.blocks(200);
    CHECK(std::fabs(phase() - r.midi().nudgeOffset()) < 0.002); // the offset is kept
    r.midi().resetNudge();
    CHECK(r.midi().nudgeOffset() == 0.0);
    r.blocks(400);
    CHECK(std::fabs(phase()) < 0.002);
}

TEST_CASE("A.1 TOUCH STRIP PITCH RANGE: 2 / 4 / 12 semitones (also PB RX range)")
{
    for (const int semis : {2, 4, 12})
    {
        Rig r;
        r.e->ribbon().setPitchRange(-100 * semis, 100 * semis);
        r.in(r.frame() + 1, {0xE0, 0x7F, 0x7F}); // full up on CH1
        r.blocks(2);
        const float c = engine::mod::pitchOffsetCents(
            r.e->matrix().contribution(0, params::ParamId::PlaybackPitch, engine::mod::ModSource::PitchBend));
        CHECK(std::fabs(c - 100.0f * static_cast<float>(semis)) < 1.0f);
    }
}

TEST_CASE("A.1 PATTERN QUANTIZE: STEP / BAR / PATTERN governs the CC32 timing")
{
    Rig r;
    r.e->switcher().setUnit(model::QuantizeUnit::Bar);
    r.play(120.0);
    r.blocks(20); // ~0.03 quarters into bar 1
    cc(r, 0, 0, 2);
    r.blocks(10);
    cc(r, 0, 32, 3);
    r.blocks(2);
    CHECK(r.e->switcher().state().scene == 0);
    CHECK(r.e->switcher().state().pendingScene == 1);
    CHECK(r.e->switcher().state().pendingPattern == 2);
    r.blocks(static_cast<int>(4 * 0.5 * kRate / kBlock)); // past the bar line
    CHECK(r.e->switcher().state().scene == 1);
    CHECK(r.e->switcher().state().pattern == 2);
}

TEST_CASE("A.1 MidiTrackData, ScaleSettingMidi: per scene x track")
{
    Rig r;
    engine::midi_rt::TxTrack a, b;
    a.notes[0] = 50;
    b.notes[0] = 70;
    r.setType(0, TrackType::Midi, 0);
    r.setType(0, TrackType::Midi, 1);
    r.midi().setTrack(0, 0, a);
    r.midi().setTrack(1, 0, b);
    r.press(0);
    r.blocks(1);
    r.e->switcher().request(1, 0); // stopped: immediate
    r.blocks(2);
    REQUIRE(r.e->router().scene() == 1);
    r.press(0);
    r.blocks(1);
    const auto on = r.sent(0x90);
    REQUIRE(on.size() == 2);
    CHECK(on[0].bytes[1] == 50);
    CHECK(on[1].bytes[1] == 70);
}

TEST_CASE("A.1 TRANSPOSE: -24..+24 per scene x track, added to a MIDI track's sequencer notes")
{
    Rig r;
    midiTrack(r, 0);
    r.e->router().setTrackParam(0, 0, engine::notes::TrackField::Transpose, 5.0f);
    r.press(0, 0, 100, NoteSource::Sequencer);
    r.blocks(1);
    const auto on = r.sent(0x90);
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 65);
}

// ============================================================================ A.2 Output routing

TEST_CASE("A.2 DIN jack: unit / unit + DIN IN / unit + USB IN / DIN IN only (hardware) / USB IN only (software)")
{
    using midi::DinOutMode;
    struct Row
    {
        DinOutMode mode;
        bool unit;
        std::uint32_t from;
        bool thru, hardware;
    };
    for (const Row row : {Row {DinOutMode::Out, true, 0u, false, false}, Row {DinOutMode::OutMidiIn, true, 1u, false, false},
                          Row {DinOutMode::OutUsbIn, true, 2u, false, false},
                          Row {DinOutMode::ThruMidiIn, false, 0u, true, true},
                          Row {DinOutMode::ThruUsbIn, false, 2u, true, false}})
    {
        const auto r = midi::route(row.mode, midi::UsbOutMode::Out, 0, 1, true);
        CHECK(((r.unitOut & 1u) != 0) == row.unit);
        CHECK(r.from[0] == row.from);
        CHECK(((r.thru & 1u) != 0) == row.thru);
        CHECK(r.hardwareThru == row.hardware);
    }
}

TEST_CASE("A.2 USB-B jack: unit / unit + DIN IN")
{
    CHECK(midi::route(midi::DinOutMode::Out, midi::UsbOutMode::Out, 0, 1, true).from[1] == 0u);
    CHECK(midi::route(midi::DinOutMode::Out, midi::UsbOutMode::OutMidiIn, 0, 1, true).from[1] == 1u);
}

TEST_CASE("A.2 v2 additions: SysEx atomic, incoming realtime filtered while our clock / S/S/C is out, FE passed")
{
    midi::OwnOutput own {true, true, true};
    for (std::uint8_t s : {0xF8, 0xFA, 0xFB, 0xFC, 0xF2})
        CHECK_FALSE(midi::mergePasses(s, own));
    CHECK(midi::mergePasses(0xFE, own));
    CHECK(midi::mergePasses(0xF0, own)); // SysEx: forwarded (atomically, midi::Writer; tests/unit/midi/test_writer)
}

// ============================================================================ A.3 Receive

TEST_CASE("A.3 Note 0-15, any channel: trigger TRACK n+1")
{
    Rig r;
    noteIn(r, 7, 4);  // CH8, note 4 → track 5
    noteIn(r, 0, 15); // CH1, note 15 → track 16
    r.blocks(2);
    REQUIRE(ons(r, 4).size() == 1);
    CHECK(ons(r, 4)[0].e.semitones == 0);
    CHECK(ons(r, 15).size() == 1);
    CHECK(countMidiOns(r) == 2);
    Rig m; // MIDI / AS-1 tracks never receive notes
    m.setType(4, TrackType::Midi);
    noteIn(m, 0, 4);
    m.blocks(2);
    CHECK(ons(m, 4).empty());
}

TEST_CASE("A.3 Note 24-72, mapped channel: PITCH = note - 48 (+/-24; M.TMP +/-12)")
{
    Rig r;
    noteIn(r, 0, 72);
    noteIn(r, 0, 24, 100, 0, 2);
    noteIn(r, 0, 23, 100, 0, 3); // outside: ignored
    noteIn(r, 0, 73, 100, 0, 4);
    r.blocks(2);
    const auto v = ons(r, 0);
    REQUIRE(v.size() == 2);
    CHECK(v[0].e.semitones == 24);
    CHECK(v[1].e.semitones == -24);
    CHECK(countMidiOns(r) == 2);
    REQUIRE(engine::bridge::applyParam(*r.e, params::ParamId::PlaybackStretch,
                                       base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}),
                                       static_cast<float>(model::StretchMode::MasterTempo)));
    r.clear();
    noteIn(r, 0, 72);
    r.blocks(2);
    REQUIRE(ons(r, 0).size() == 1);
    CHECK(ons(r, 0)[0].e.semitones == 12);
}

TEST_CASE("A.3 Note Off, mapped/any: releases the voices of the same (port, ch, note)")
{
    Rig r;
    r.midi().setInChannel(3, 1);
    noteIn(r, 0, 60);
    r.blocks(2);
    REQUIRE(countMidiOns(r) == 2);
    r.clear();
    noteIn(r, 0, 60, 0, 1); // another port: not ours
    noteIn(r, 0, 61, 0);    // another key
    r.blocks(2);
    CHECK(r.notes.empty());
    noteIn(r, 0, 60, 0); // Note On velocity 0 = Off
    r.blocks(2);
    int offs = 0;
    for (const auto& h : r.notes)
        offs += h.e.kind == NoteKind::Off ? 1 : 0;
    CHECK(offs == 2);
    CHECK(r.heard(0).size() == 1);
    CHECK(r.heard(3).size() == 1);
}

namespace
{
void checkCcRow(std::initializer_list<std::pair<int, params::ParamId>> row)
{
    for (const auto& [number, id] : row)
    {
        INFO("CC " << number);
        const auto* spec = params::forMidiCc(number);
        REQUIRE(spec != nullptr);
        CHECK(spec->id == id);
        if (spec->type == params::ParamType::Frames)
            continue; // over the sample: the next test
        Rig r;
        cc(r, 0, number, 100);
        r.blocks(2);
        const auto ev = paramEvents(r, id);
        REQUIRE(ev.size() == 1);
        CHECK(ev[0].track == 0);
        CHECK(ev[0].amount == static_cast<float>(spec->fromMidi(100)));
        // THRU tracks receive CCs too; MIDI tracks do not.
        Rig t;
        t.setType(0, TrackType::Thru);
        t.setType(1, TrackType::Midi);
        t.midi().setInChannel(1, 1);
        cc(t, 0, number, 100);
        t.blocks(2);
        const auto evt = paramEvents(t, id);
        REQUIRE(evt.size() == 1);
        CHECK(evt[0].track == 0);
    }
}
} // namespace

TEST_CASE("A.3 CC 7 / 10 / 14 / 15 / 16 / 17 / 18: Volume / Pan / Time stretch / Loop / Trigger mode / Send / Mute")
{
    using P = params::ParamId;
    checkCcRow({{7, P::TrackVolume}, {10, P::TrackPan}, {14, P::PlaybackStretch}, {15, P::PlaybackLoop},
                {16, P::TrackTriggerMode}, {17, P::SendAmount}, {18, P::TrackMute}});
}

TEST_CASE("A.3 CC 20 / 21 / 22 / 23: Pitch / Start / Loop start / Length")
{
    using P = params::ParamId;
    checkCcRow({{20, P::PlaybackPitch}, {21, P::PlaybackStart}, {22, P::PlaybackLoopStart}, {23, P::PlaybackLength}});
    Rig r; // START / LOOP START / LENGTH run over the track's sample: no sample, nothing to move
    cc(r, 0, 21, 64);
    r.blocks(2);
    CHECK(paramEvents(r, params::ParamId::PlaybackStart).empty());
}

TEST_CASE("A.3 CC 26 / 27 / 28 / 29: Velocity / Attack / Hold / Release")
{
    using P = params::ParamId;
    checkCcRow({{26, P::EnvVelocity}, {27, P::EnvAttack}, {28, P::EnvHold}, {29, P::EnvRelease}});
}

TEST_CASE("A.3 CC 46-51 / 63-68: FX1 knob 1-6 / FX2 knob 1-6")
{
    Rig r;
    const int fx1 = engine::fxbank::insertSlot(0, 0), fx2 = engine::fxbank::insertSlot(0, 1);
    r.e->setFxType(0, fx1, 0);
    r.e->setFxType(0, fx2, 1);
    cc(r, 0, 46, 127);
    cc(r, 0, 68, 0);
    cc(r, 0, 51, 127);
    r.blocks(2);
    CHECK(r.e->fxScene(0).slot[static_cast<std::size_t>(fx1)].params[0] == 1.0f);
    CHECK(r.e->fxScene(0).slot[static_cast<std::size_t>(fx1)].params[base::kKnobs - 1] == 1.0f);
    CHECK(r.e->fxScene(0).slot[static_cast<std::size_t>(fx2)].params[base::kKnobs - 1] == 0.0f);
    const auto ev = r.events(engine::EngineEvent::Kind::MidiParam);
    REQUIRE(ev.size() == 3);
    CHECK(ev[0].value == static_cast<int>(params::ParamId::Fx1P1));
    CHECK(ev[1].value == static_cast<int>(params::ParamId::Fx1P1) + 2 * base::kKnobs - 1);
    Rig off; // an Off slot ignores its knobs
    cc(off, 0, 46, 127);
    off.blocks(2);
    CHECK(off.events(engine::EngineEvent::Kind::MidiParam).empty());
}

TEST_CASE("A.3 CC 54 / 55 / 56: Offset / Retrigger count / Retrigger speed")
{
    using P = params::ParamId;
    checkCcRow({{54, P::SeqOffset}, {55, P::SeqRetriggerCount}, {56, P::SeqRetriggerSpeed}});
}

TEST_CASE("A.3 CC 60 / 61 / 62: LFO speed / depth / phase offset")
{
    using P = params::ParamId;
    checkCcRow({{60, P::LfoSpeed}, {61, P::LfoDepth}, {62, P::LfoPhase}});
}

TEST_CASE("A.3 CC 0 then CC 32, any channel: select scene / pattern")
{
    {
        Rig r; // stopped: immediate; ≥ 16 → 16; any channel
        cc(r, 9, 0, 3);
        r.blocks(1);
        cc(r, 4, 32, 100);
        r.blocks(3);
        CHECK(r.e->switcher().state().scene == 2);
        CHECK(r.e->switcher().state().pattern == base::kPatterns - 1);
    }
    {
        Rig r; // 0 is ignored
        cc(r, 0, 0, 0);
        r.blocks(1);
        cc(r, 0, 32, 0);
        r.blocks(3);
        CHECK(r.e->switcher().state().scene == 0);
        CHECK(r.e->switcher().state().pattern == 0);
    }
    {
        Rig r; // other MIDI is ignored while the CC0 waits; ending notes pass
        cc(r, 0, 0, 2);
        r.blocks(1);
        noteIn(r, 0, 5);
        r.blocks(2);
        CHECK(countMidiOns(r) == 0);
        cc(r, 0, 32, 1);
        r.blocks(2);
        CHECK(r.e->switcher().state().scene == 1);
        noteIn(r, 0, 5);
        r.blocks(2);
        CHECK(countMidiOns(r) == 1);
    }
    {
        Rig r; // a pending CC0 times out after 1 s
        cc(r, 0, 0, 2);
        r.blocks(static_cast<int>(1.1 * kRate / kBlock));
        noteIn(r, 0, 5);
        r.blocks(2);
        CHECK(countMidiOns(r) == 1);
    }
    {
        Rig r; // disabled while SAMPLING / EDIT is open
        r.e->sampling().setScreenOpen(true);
        cc(r, 0, 0, 2);
        r.blocks(1);
        cc(r, 0, 32, 2);
        r.blocks(3);
        CHECK(r.e->switcher().state().scene == 0);
        r.e->sampling().setScreenOpen(false);
        r.e->switcher().setSwitchable(false);
        cc(r, 0, 0, 2);
        r.blocks(1);
        cc(r, 0, 32, 2);
        r.blocks(3);
        CHECK(r.e->switcher().state().scene == 0);
    }
}

TEST_CASE("A.3 CC 123 (and 120, v2), mapped: ALL NOTE OFF of the channel's tracks")
{
    for (const int number : {123, 120})
    {
        Rig r;
        r.setType(1, TrackType::Thru);
        r.midi().setInChannel(1, 1);
        cc(r, 0, number, 0);
        r.blocks(2);
        int allOff = 0;
        for (const auto& h : r.notes)
            allOff += h.e.kind == NoteKind::AllOff ? 1 : 0;
        CHECK(allOff == 2);
        CHECK(r.heard(0).size() == 1);
        CHECK(r.heard(1).size() == 1);
    }
}

TEST_CASE("A.3 Pitch bend, mapped: strip PITCH mode only, R(v-8192)/8191 up, R(8192-v)/8192 down, SAMPLE only")
{
    Rig r;
    r.e->ribbon().setPitchRange(-200, 200);
    r.setType(1, TrackType::Midi);
    r.midi().setInChannel(1, 1);
    const auto cents = [&](int t) {
        return engine::mod::pitchOffsetCents(
            r.e->matrix().contribution(t, params::ParamId::PlaybackPitch, engine::mod::ModSource::PitchBend));
    };
    r.in(r.frame() + 1, {0xE0, 0x00, 0x00}); // v = 0: −R
    r.blocks(2);
    CHECK(std::fabs(cents(0) + 200.0f) < 0.5f);
    CHECK(cents(1) == 0.0f);
    r.in(r.frame() + 1, {0xE0, 0x00, 0x60}); // v = 12288: R · 4096 / 8191
    r.blocks(2);
    CHECK(std::fabs(cents(0) - 200.0f * 4096.0f / 8191.0f) < 0.5f);
    r.e->ribbon().setMode(engine::mod::Ribbon::Mode::Repeat); // leaving PITCH releases the bend
    r.in(r.frame() + 1, {0xE0, 0x7F, 0x7F});
    r.blocks(2);
    CHECK(cents(0) == 0.0f); // not PITCH: ignored
}

TEST_CASE("A.3 Program change, aftertouch, SysEx: not received")
{
    Rig r;
    r.in(r.frame() + 1, {0xC0, 5});
    r.in(r.frame() + 1, {0xD0, 64});
    r.in(r.frame() + 1, {0xA0, 60, 64});
    r.blocks(2);
    CHECK(r.notes.empty());
    CHECK(r.events(engine::EngineEvent::Kind::MidiParam).empty());
    CHECK(r.midi().stats().ignored == 3);
    // SysEx never reaches the engine: the hub carries 1–3 byte messages (midi::Parser hands SysEx to the merge only).
    STATIC_REQUIRE(sizeof(engine::midi_rt::MidiInEvent::bytes) == 3);
}

TEST_CASE("A.3 F8, sync port: only from the selected SYNC SOURCE port and with IN CLOCK")
{
    Rig r;
    r.midi().setSyncSource(SyncSource::DinMidi);
    for (int i = 0; i < 3; ++i)
    {
        rt(r, 0xF8, 0);
        rt(r, 0xF8, 2);
        r.blocks(20);
    }
    CHECK(r.midi().stats().ticksIn == 3);
}

TEST_CASE("A.3 FA / FB / FC: with IN START/STOP/CONTINUE")
{
    Rig r;
    rt(r, 0xFA);
    r.blocks(2);
    CHECK(r.e->transport().playing());
    r.blocks(100);
    rt(r, 0xFC);
    r.blocks(2);
    CHECK_FALSE(r.e->transport().playing());
    const double at = r.e->transport().ppq();
    CHECK(at > 0.0);
    rt(r, 0xFB);
    r.blocks(2);
    CHECK(r.e->transport().playing());
    CHECK(r.e->transport().ppq() > at);
    rt(r, 0xFA); // Start while playing: from the top
    r.blocks(2);
    CHECK(r.e->transport().playing());
    CHECK(r.e->transport().ppq() < at);
}

TEST_CASE("A.3 F2: with IN SONG POSITION; playback position from SPP")
{
    Rig r;
    r.in(r.frame() + 1, {0xF2, 0x10, 0x01}); // 144 sixteenths = quarter 36
    r.blocks(2);
    CHECK(r.e->transport().ppq() == 36.0);
    rt(r, 0xFB);
    r.blocks(2);
    CHECK(r.e->transport().playing());
    CHECK(r.e->transport().ppq() > 36.0);
}

// ============================================================================ A.4 Transmit

TEST_CASE("A.4 NOTE: C0-B9 (0-119), default C5 (60), a step's NOTE lock")
{
    Rig r;
    midiTrack(r, 0);
    CHECK(r.midi().track(0, 0).notes[0] == 60);
    r.press(0, 5);
    r.blocks(1);
    auto on = r.sent(0x90);
    REQUIRE(on.size() == 1);
    CHECK(on[0].bytes[1] == 60);
    CHECK(on[0].frame == 5);
    std::array<float, model::kLockSlotCount> values {};
    values[static_cast<std::size_t>(model::LockSlot::MidiNote)] = 72.0f;
    engine::notes::LockSet locks;
    locks.mask = 1ull << static_cast<int>(model::LockSlot::MidiNote);
    locks.values = values.data();
    engine::notes::NoteEvent n;
    n.track = 0;
    n.velocity = 100;
    n.source = NoteSource::Sequencer;
    n.locks = &locks;
    r.e->router().push(n);
    r.blocks(1);
    on = r.sent(0x90);
    REQUIRE(on.size() == 2);
    CHECK(on[1].bytes[1] == 72);
    REQUIRE(r.midi().setTrackParam(0, 0, params::ParamId::MidiNote, 200.0f));
    CHECK(r.midi().track(0, 0).notes[0] == 119);
}

TEST_CASE("A.4 VELOCITY: OFF, 1-127, default 100; OFF = the pad / step velocity")
{
    Rig r;
    midiTrack(r, 0);
    r.press(0, 0, 40);
    r.blocks(1);
    engine::midi_rt::TxTrack off;
    off.velocity = 0;
    r.midi().setTrack(0, 0, off);
    r.press(0, 0, 40);
    r.blocks(1);
    const auto on = r.sent(0x90);
    REQUIRE(on.size() == 2);
    CHECK(on[0].bytes[2] == 100);
    CHECK(on[1].bytes[2] == 40);
}

TEST_CASE("A.4 LENGTH: 0.25-64 STEP, default 1, the gate -> its paired Note Off")
{
    for (const float steps : {1.0f, 0.25f, 4.0f})
    {
        Rig r;
        engine::midi_rt::TxTrack tx;
        tx.length = steps;
        midiTrack(r, 0, tx);
        r.e->transport().setTempo(120.0);
        r.press(0, 3);
        r.blocks(static_cast<int>(static_cast<double>(steps) * 0.125 * kRate / kBlock) + 3);
        const auto on = r.sent(0x90), offs = r.sent(0x80);
        REQUIRE(on.size() == 1);
        REQUIRE(offs.size() == 1);
        CHECK(offs[0].bytes[1] == on[0].bytes[1]);
        CHECK(offs[0].frame - on[0].frame == std::llround(static_cast<double>(steps) * 0.125 * kRate));
    }
}

TEST_CASE("A.4 NOTE2-4: -127..OFF..+127 relative, default OFF, not on AS-1")
{
    engine::midi_rt::TxTrack tx;
    tx.notes = {60, 4, 7, 0};
    {
        Rig r;
        midiTrack(r, 0, tx);
        r.press(0);
        r.blocks(1);
        const auto on = r.sent(0x90);
        REQUIRE(on.size() == 3);
        CHECK(on[0].bytes[1] == 60);
        CHECK(on[1].bytes[1] == 64);
        CHECK(on[2].bytes[1] == 67);
    }
    {
        Rig r;
        midiTrack(r, 0, tx, TrackType::As1);
        r.press(0);
        r.blocks(1);
        const auto on = r.sent(0x90);
        REQUIRE(on.size() == 1);
        CHECK(on[0].bytes[1] == 60);
    }
    {
        Rig r; // two of NOTE…NOTE4 on one key: sent once
        engine::midi_rt::TxTrack same;
        same.notes = {60, 12, 12, 0};
        midiTrack(r, 0, same);
        r.press(0);
        r.blocks(1);
        CHECK(r.sent(0x90).size() == 2);
    }
}

TEST_CASE("A.4 CC1 P1 / P2: Pitch Bend / After Touch (fixed), value 0, ACTIVE off; sent with each trigger when ACTIVE")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    midiTrack(r, 0, tx);
    r.press(0);
    r.blocks(1);
    CHECK(r.sent(0xE0).empty());
    CHECK(r.sent(0xD0).empty());
    tx.pitchBendActive = tx.aftertouchActive = true;
    tx.pitchBend = 100;
    tx.aftertouch = 33;
    r.midi().setTrack(0, 0, tx);
    const std::int64_t when = r.frame() + 7;
    r.press(0, 7);
    r.press(0, 30);
    r.blocks(1);
    const auto pb = r.sent(0xE0), at = r.sent(0xD0);
    REQUIRE(pb.size() == 2); // EVERY TRIGGER (the manual)
    CHECK((pb[0].bytes[1] | pb[0].bytes[2] << 7) == 8192 + 100);
    REQUIRE(at.size() == 2);
    CHECK(at[0].bytes[1] == 33);
    CHECK(pb[0].frame == when);
    // Before the trigger's note on the same frame.
    std::size_t iPb = 0, iOn = 0;
    for (std::size_t i = 0; i < r.out.size(); ++i)
        if (r.out[i].port == 0 && r.out[i].frame == when)
        {
            if ((r.out[i].bytes[0] & 0xF0) == 0xE0)
                iPb = i;
            if ((r.out[i].bytes[0] & 0xF0) == 0x90)
                iOn = i;
        }
    CHECK(iPb < iOn);
}

TEST_CASE("A.4 CC1 P3-6: CC 7 / 1 / 2 / 10 (MIDI); 70 / 71 / 78 / 79 (AS-1)")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    tx.ccActive[0] = tx.ccActive[3] = true;
    tx.ccValue[0] = 90;
    tx.ccValue[3] = 20;
    midiTrack(r, 0, tx);
    r.press(0);
    r.blocks(1);
    auto ccs = ccsSent(r);
    REQUIRE(ccs.size() == 2);
    CHECK(ccs[0].bytes[1] == 7);
    CHECK(ccs[0].bytes[2] == 90);
    CHECK(ccs[1].bytes[1] == 10);
    tx.cc1Bypass = true; // bypassed: not sent
    r.midi().setTrack(0, 0, tx);
    r.clear();
    r.press(0);
    r.blocks(1);
    CHECK(ccsSent(r).empty());
    const auto as1 = midi::defaultsFor(midi::toraizAs1());
    CHECK(as1.ccNumber[0] == 70);
    CHECK(as1.ccNumber[3] == 79);
}

TEST_CASE("A.4 CC2 P1-6: CC 71-76 (MIDI); 47 / 54 / 50 / 51 / 52 / 53 (AS-1)")
{
    Rig r;
    engine::midi_rt::TxTrack tx;
    for (int i = 4; i < engine::midi_rt::kCcSlots; ++i)
        tx.ccActive[static_cast<std::size_t>(i)] = true;
    midiTrack(r, 0, tx);
    r.midi().setCcResend(engine::midi_rt::CcResend::OnChange); // ours: a repeat is skipped
    r.press(0);
    r.blocks(1);
    r.press(0);
    r.blocks(1);
    const auto ccs = ccsSent(r);
    REQUIRE(ccs.size() == static_cast<std::size_t>(base::kKnobs));
    for (int k = 0; k < base::kKnobs; ++k)
        CHECK(ccs[static_cast<std::size_t>(k)].bytes[1] == 71 + k);
    const auto as1 = midi::defaultsFor(midi::toraizAs1());
    CHECK(as1.ccNumber[4] == 47);
    CHECK(as1.ccNumber[5] == 54);
}

TEST_CASE("A.4 BANK MSB / LSB / PROG: CC0, CC32, PC on confirm, type change, scene change, first Start; AS-1 NRPN")
{
    {
        Rig r; // generic MIDI: CC0, CC32, PC on the first block of a MIDI track (project load)
        engine::midi_rt::TxTrack tx;
        tx.bankMsb = 1;
        tx.bankLsb = 2;
        tx.program = 3;
        midiTrack(r, 0, tx);
        r.blocks(1);
        auto ccs = r.sent(0xB0);
        REQUIRE(ccs.size() == 2);
        CHECK((ccs[0].bytes[1] == 0 && ccs[0].bytes[2] == 1));
        CHECK((ccs[1].bytes[1] == 32 && ccs[1].bytes[2] == 2));
        auto pc = r.sent(0xC0);
        REQUIRE(pc.size() == 1);
        CHECK(pc[0].bytes[1] == 3);
        r.blocks(5);
        CHECK(r.sent(0xC0).size() == 1); // not repeated
        r.midi().requestBankProgram();   // the popup's confirm / a type change
        r.blocks(1);
        CHECK(r.sent(0xC0).size() == 2);
        r.play();
        r.blocks(1);
        CHECK(r.sent(0xC0).size() == 3); // the first Start
        r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
        r.blocks(1);
        r.play();
        r.blocks(1);
        CHECK(r.sent(0xC0).size() == 3); // not every Start
    }
    {
        Rig r; // AS-1: the NRPN 1030 = 1 preamble first
        engine::midi_rt::TxTrack tx;
        tx.bankLsb = 7; // F3
        tx.program = 41;
        midiTrack(r, 0, tx, TrackType::As1);
        r.blocks(1);
        const auto ccs = r.sent(0xB0);
        REQUIRE(ccs.size() == 6);
        const int expect[6][2] = {{99, 8}, {98, 6}, {6, 0}, {38, 1}, {0, 0}, {32, 7}}; // lint-ok: the message rows
        for (std::size_t i = 0; i < ccs.size(); ++i)
        {
            CHECK(ccs[i].bytes[1] == expect[i][0]);
            CHECK(ccs[i].bytes[2] == expect[i][1]);
        }
        REQUIRE(r.sent(0xC0).size() == 1);
        CHECK(r.sent(0xC0)[0].bytes[1] == 41);
        char name[8];
        midi::as1BankName(7, name, sizeof name);
        CHECK(std::string(name) == "F3");
    }
}

TEST_CASE("A.4 Clock: 24 PPQN; FA from top; F2 + FB resume; FC stop; regenerated when slaved")
{
    Rig r;
    r.play(120.0);
    r.blocks(static_cast<int>(0.5 * kRate / kBlock) + 1); // one quarter at 120 BPM (22,050 frames) and a bit
    CHECK(r.sent(0xFA).size() == 1);
    CHECK(r.sent(0xF8).size() == static_cast<std::size_t>(base::kPpqn) + 1); // ticks 0…24 of [0, 22,080)
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
    r.blocks(1);
    CHECK(r.sent(0xFC).size() == 1);
    r.e->transport().command(engine::TransportCmd {engine::TransportCmd::Continue, 0.0});
    r.blocks(1);
    CHECK(r.sent(0xF2).size() == 1);
    CHECK(r.sent(0xFB).size() == 1);
    // Regenerated when slaved: tests/unit/midi/test_clock_sync ("the clock out follows the clock in tick for tick").
}

TEST_CASE("A.4 AS-1 CC names (picker): \"MIDI CC #3 (Arpeggiator / Sequencer BPM)\"")
{
    const auto& p = midi::toraizAs1();
    char buf[64];
    midi::ccCaption(p, 3, buf, sizeof buf);
    CHECK(std::string(buf) == "MIDI CC #3 (Arpeggiator / Sequencer BPM)");
    CHECK(midi::ccName(p, 102) == "LPF Cutoff");
    CHECK(midi::ccName(p, 109) == "HPF Velocity");
    CHECK(midi::ccName(p, 65) == "Glide On");
}

TEST_CASE("C12 F2 SPP: decode helpers, locate while stopped, during internal play, and pendingStart under external sync")
{
    using engine::midi_rt::decodeSongPositionBeats;
    using engine::midi_rt::songPositionBeatsToPpq;

    CHECK(decodeSongPositionBeats(0x00, 0x00) == 0);
    CHECK(songPositionBeatsToPpq(0) == 0.0);
    CHECK(decodeSongPositionBeats(0x10, 0x01) == 144);
    CHECK(songPositionBeatsToPpq(144) == 36.0);
    CHECK(decodeSongPositionBeats(0x7F, 0x7F) == 16383);
    CHECK(songPositionBeatsToPpq(16383) == Catch::Approx(16383.0 * 0.25));
    CHECK(decodeSongPositionBeats(0x85, 0x82) == (5 | (2 << 7))); // bit 7 masked

    // 1. Stopped: enabled locates, disabled ignores.
    {
        Rig r;
        r.midi().setEnable(false, Enable::SongPosition, true);
        r.in(r.frame() + 1, {0xF2, 0x20, 0x00}); // 32 sixteenths = 8.0 quarters
        r.blocks(2);
        CHECK(r.e->transport().ppq() == 8.0);

        r.midi().setEnable(false, Enable::SongPosition, false);
        r.in(r.frame() + 1, {0xF2, 0x40, 0x00});
        r.blocks(2);
        CHECK(r.e->transport().ppq() == 8.0);
    }

    // 2. Internal play: enabled locates immediately while playing; disabled ignores.
    {
        Rig r;
        r.play(120.0);
        r.blocks(5);
        r.midi().setEnable(false, Enable::SongPosition, true);
        r.in(r.frame() + 1, {0xF2, 0x40, 0x00}); // 64 sixteenths = 16.0 quarters
        r.blocks(2);
        CHECK(r.e->transport().playing());
        CHECK(r.e->transport().ppq() >= 16.0);

        r.midi().setEnable(false, Enable::SongPosition, false);
        const double before = r.e->transport().ppq();
        r.in(r.frame() + 1, {0xF2, 0x00, 0x00});
        r.blocks(2);
        CHECK(r.e->transport().ppq() > before);
    }

    // 3. External sync pendingStart (FA received, waiting for first F8): F2 updates startPpq_ when enabled, ignored
    // when disabled.
    {
        Rig r;
        r.midi().setSyncSource(SyncSource::DinMidi);
        r.midi().setEnable(false, Enable::StartStop, true);
        r.midi().setEnable(false, Enable::SongPosition, true);
        r.blocks(1);
        rt(r, 0xFA, 0); // sets pendingStart_ = Start, startPpq_ = 0.0
        r.blocks(1);
        r.in(r.frame() + 1, {0xF2, 0x20, 0x00}, 0); // 32 sixteenths = 8.0 quarters
        r.blocks(1);
        rt(r, 0xF8, 0);
        r.blocks(2);
        CHECK(r.e->transport().playing());
        CHECK(r.e->transport().ppq() >= 8.0);
    }
    {
        Rig r;
        r.midi().setSyncSource(SyncSource::DinMidi);
        r.midi().setEnable(false, Enable::StartStop, true);
        r.midi().setEnable(false, Enable::SongPosition, false);
        r.blocks(1);
        rt(r, 0xFA, 0);
        r.blocks(1);
        r.in(r.frame() + 1, {0xF2, 0x40, 0x00}, 0);
        r.blocks(1);
        rt(r, 0xF8, 0);
        r.blocks(2);
        CHECK(r.e->transport().playing());
        CHECK(r.e->transport().ppq() < 1.0);
    }
}

TEST_CASE("C9 external sync nudge: ControlId::Nudge accumulates clamped [-4, +4], exposes UiFeed::nudgeOffsetMs, "
          "ControlId::MidiNudgeReset clears")
{
    using engine::bridge::ControlId;
    using engine::midi_rt::BeatGrid;

    Rig r;
    engine::bridge::EngineBridge bridge(*r.e);
    r.midi().setSyncSource(SyncSource::ProDjLink);
    BeatGrid g;
    g.valid = true;
    g.beatNs = 0;
    g.bpm = 120.0;
    g.mode = BeatGrid::Beat;
    r.midi().hub().publishGrid(g);

    auto runAudioPeriods = [&](int periods) {
        std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        std::array<float*, engine::Engine::kOutputs> out {};
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (int k = 0; k < periods; ++k)
        {
            engine::AudioIO io {};
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            r.e->process(io);
        }
    };

    r.play(120.0);
    runAudioPeriods(10);
    CHECK(r.midi().nudgeOffset() == 0.0);
    CHECK(r.e->uiFeed().nudgeOffsetMs == 0.0f);

    // Positive nudge accumulates nudgeOffset_ and publishes positive nudgeOffsetMs in UiFeed.
    bridge.control(ControlId::Nudge, 1.0f);
    runAudioPeriods(100);
    bridge.control(ControlId::Nudge, 0.0f);
    runAudioPeriods(2);
    const double midOffset = r.midi().nudgeOffset();
    CHECK(midOffset > 0.005);
    CHECK(r.e->uiFeed().nudgeOffsetMs == Catch::Approx(static_cast<float>(midOffset * 60000.0 / 120.0)).margin(1e-3f));

    // Saturates at +4.0 quarters clamp.
    bridge.control(ControlId::NudgeAmount, 50.0f);
    bridge.control(ControlId::Nudge, 1.0f);
    runAudioPeriods(3500);
    bridge.control(ControlId::Nudge, 0.0f);
    runAudioPeriods(2);
    CHECK(r.midi().nudgeOffset() == Catch::Approx(4.0));
    CHECK(r.e->uiFeed().nudgeOffsetMs == Catch::Approx(2000.0f).margin(1e-2f));

    // ControlId::MidiNudgeReset clears both nudgeOffset_ and UiFeed::nudgeOffsetMs.
    bridge.control(ControlId::MidiNudgeReset, 0.0f);
    runAudioPeriods(2);
    CHECK(r.midi().nudgeOffset() == 0.0);
    CHECK(r.e->uiFeed().nudgeOffsetMs == 0.0f);

    // Negative nudge saturates at -4.0 quarters clamp and resets cleanly too.
    bridge.control(ControlId::Nudge, -1.0f);
    runAudioPeriods(3500);
    CHECK(r.midi().nudgeOffset() == Catch::Approx(-4.0));
    CHECK(r.e->uiFeed().nudgeOffsetMs == Catch::Approx(-2000.0f).margin(1e-2f));
    bridge.control(ControlId::MidiNudgeReset, 0.0f);
    runAudioPeriods(2);
    CHECK(r.midi().nudgeOffset() == 0.0);
    CHECK(r.e->uiFeed().nudgeOffsetMs == 0.0f);
    CHECK(r.e->transport().transport().nudge() == 0);
}

TEST_CASE("BL-07 MidiStage: nudgeOffset accumulates at 1x when phase-locked and stays zero otherwise", "[midi][sync]")
{
    using engine::midi_rt::BeatGrid;
    using engine::midi_rt::SyncSource;

    // PRO DJ LINK BeatGrid::Beat (phase locked): +10 % and -10 % accumulate symmetrically at the 1x rate.
    {
        Rig r;
        r.midi().setSyncSource(SyncSource::ProDjLink);
        BeatGrid g;
        g.valid = true;
        g.bpm = 120.0;
        g.mode = BeatGrid::Beat;
        g.beatFrame = 0.0;
        g.beatNs = 0;
        r.midi().hub().publishGrid(g);
        r.play(120.0);
        r.e->transport().setNudgeAmount(10.0f);
        r.blocks(2); // the grid arrives and the correction hook is installed

        const double qpf = 120.0 / (60.0 * kRate);
        const int n = 10;

        r.e->transport().setNudge(1);
        const double before = r.midi().nudgeOffset();
        r.blocks(n);
        CHECK(r.midi().nudgeOffset() == Catch::Approx(before + 0.10 * qpf * kBlock * n).margin(1e-8));

        r.e->transport().setNudge(-1);
        const double mid = r.midi().nudgeOffset();
        r.blocks(n);
        CHECK(r.midi().nudgeOffset() == Catch::Approx(mid - 0.10 * qpf * kBlock * n).margin(1e-8));

        // Releasing nudge keeps the accumulated offset and stops accumulating (no tempo / (1 + amount) fall).
        r.e->transport().setNudge(0);
        const double held = r.midi().nudgeOffset();
        r.blocks(n);
        CHECK(r.midi().nudgeOffset() == held);
    }

    // BeatGrid::Bpm (tempo only, no phase lock): nudgeOffset stays 0.
    {
        Rig r;
        r.midi().setSyncSource(SyncSource::ProDjLink);
        BeatGrid g;
        g.valid = true;
        g.bpm = 120.0;
        g.mode = BeatGrid::Bpm;
        r.midi().hub().publishGrid(g);
        r.play(120.0);
        r.e->transport().setNudgeAmount(50.0f);
        r.blocks(2);
        r.e->transport().setNudge(1);
        r.blocks(20);
        CHECK(r.midi().nudgeOffset() == 0.0);
    }

    // Unlocked / lost DIN clock (no ticks): nudgeOffset stays 0.
    {
        Rig r;
        r.midi().setSyncSource(SyncSource::DinMidi);
        r.play(120.0);
        r.e->transport().setNudgeAmount(50.0f);
        r.blocks(2);
        REQUIRE_FALSE(r.midi().follower().locked());
        r.e->transport().setNudge(1);
        r.blocks(20);
        CHECK(r.midi().nudgeOffset() == 0.0);
    }
}
