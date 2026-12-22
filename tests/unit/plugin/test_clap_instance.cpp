// The CLAP instance (plugin/clap/Instance, plan §10.2): PR #16's port-layout and mono/stereo scenarios on its effect
// fixture, then the behaviour fixture for the lifecycle and its thread checks, both note dialects, parameters and
// the value cache, state, timers and on_main_thread. The audio side runs on a real-time-marked thread (no
// allocation allowed there).
#include "PluginTestUtil.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Events.h"

#include <clap/ext/params.h>

#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

#include <catch_amalgamated.hpp>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Lifecycle;
using plugin::clap::NoteDialect;
using plugin::clap::Role;
using plugintest::AudioThread;
using plugintest::Block;
using NK = engine::notes::NoteKind;

namespace
{
std::unique_ptr<Instance> make(DsoRegistry& reg, const std::string& path, const char* id, Role role = Role::Instrument)
{
    auto r = Instance::create(reg, path, id, role);
    INFO(id << ": " << (r ? std::string() : r.error().message + " " + r.error().detail));
    REQUIRE(r);
    auto inst = std::move(r.value());
    REQUIRE(inst->activate(44100.0));
    return inst;
}

engine::BlockContext context()
{
    engine::BlockContext c;
    c.bpm = 128.0;
    return c;
}
} // namespace

TEST_CASE("clap: effects respect descriptor roles and port layouts (PR #16)", "[plugin][clap][fx]")
{
    DsoRegistry reg;
    AudioThread audio;
    for (const char* id : {"test.stereo", "test.mono", "test.unsupported", "test.instrument"})
    {
        CAPTURE(id);
        const bool mono = std::string(id) == "test.mono";
        const bool usable = mono || std::string(id) == "test.stereo";
        auto r = Instance::create(reg, plugintest::effectFixture(), id, Role::Effect);
        REQUIRE(static_cast<bool>(r) == usable);
        if (! r)
            continue;
        auto& fx = *r.value();
        REQUIRE(fx.activate(44100.0));
        CHECK(fx.ports().inChannels == (mono ? 1u : 2u));
        Block in, out;
        const auto ctx = context();
        // The effect sleeps on silent input; fresh input while stopped must still be processed.
        audio.run([&] { out.wrote = fx.process(ctx, in.l.data(), in.r.data(), out.l.data(), out.r.data()); });
        CHECK_FALSE(out.wrote);
        in.l.fill(0.75f);
        in.r.fill(-0.25f);
        audio.run([&] { out.wrote = fx.process(ctx, in.l.data(), in.r.data(), out.l.data(), out.r.data()); });
        REQUIRE(out.wrote);
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            CHECK(out.l[static_cast<std::size_t>(i)] == (mono ? 0.0625f : 0.1875f));
            CHECK(out.r[static_cast<std::size_t>(i)] == (mono ? 0.0625f : -0.0625f));
        }
        CHECK(fx.hostThreadViolations() == 0);
    }
    CHECK(reg.loaded() == 1); // one load of the binary for every instance
}

TEST_CASE("clap: an instrument gets silent inputs and its mono output on both sides (PR #16)", "[plugin][clap]")
{
    DsoRegistry reg;
    AudioThread audio;
    auto inst = make(reg, plugintest::effectFixture(), "test.instrument");
    CHECK(inst->ports().outChannels == 1);
    CHECK(inst->noteDialect() == NoteDialect::Clap); // no note-ports extension: CLAP notes, as PR #16 sent
    Block out;
    const auto ctx = context();
    audio.run(
        [&]
        {
            inst->pushNote(plugintest::note(NK::On, 0, 60, 127, 1));
            out.wrote = inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
    REQUIRE(out.wrote);
    CHECK(out.l.front() == 0.25f);
    CHECK(out.r == out.l);
}

TEST_CASE("clap: lifecycle on the right threads, and a wrong-thread call is counted", "[plugin][clap][threads]")
{
    DsoRegistry reg;
    AudioThread audio;
    auto r = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(r);
    auto& inst = *r.value();
    auto& fx = plugintest::introspect(inst);
    fx.reset();
    CHECK(inst.lifecycle() == Lifecycle::Inited);
    REQUIRE(inst.activate(44100.0));
    CHECK(inst.lifecycle() == Lifecycle::Activated);
    CHECK(fx.activates == 1);

    Block out;
    const auto ctx = context();
    audio.run(
        [&]
        {
            inst.pushNote(plugintest::note(NK::On, 10, 64, 127, 7));
            out.wrote = inst.process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
    REQUIRE(out.wrote);
    CHECK(inst.lifecycle() == Lifecycle::Processing);
    CHECK(fx.starts == 1);
    CHECK(fx.lastTempo == 128.0);
    CHECK(fx.lastSteadyTime == 0);
    // Sample-accurate: silence before frame 10, the note from frame 10 on.
    CHECK(out.l[9] == 0.0f);
    CHECK(out.l[10] == 0.5f);
    CHECK(out.r[10] == 0.25f);
    CHECK(fx.lastKey == 64);
    CHECK(fx.lastNoteId == 7);
    CHECK(fx.lastEventTime == 10);

    inst.idle(0);
    CHECK(fx.mainThreadCallbacks == 1); // activate asked for a main-thread callback
    for (std::uint32_t t = 0; t <= 100; t += 5)
        inst.idle(t);
    CHECK(fx.timerTicks >= 9); // a 10 ms timer pumped by the UI frame

    CHECK(fx.wrongThread == 0);
    CHECK(inst.hostThreadViolations() == 0);
    CHECK(inst.pluginThreadViolations() == 0);

    // A main-thread call from another thread is a host error, a main-thread callback from the audio thread a
    // plug-in error: both counted.
    std::thread([&] { (void)inst.setOfflineRender(true); }).join();
    CHECK(inst.hostThreadViolations() == 1);
    const auto* hostParams =
        static_cast<const clap_host_params_t*>(inst.host()->get_extension(inst.host(), CLAP_EXT_PARAMS));
    audio.run([&] { hostParams->rescan(inst.host(), CLAP_PARAM_RESCAN_VALUES); });
    CHECK(inst.pluginThreadViolations() == 1);
}

TEST_CASE("clap: notes in the plug-in's dialect (note-ports)", "[plugin][clap][notes]")
{
    DsoRegistry reg;
    AudioThread audio;
    const auto ctx = context();
    Block out;
    const auto play = [&](Instance& inst, std::initializer_list<engine::notes::NoteEvent> events)
    {
        audio.run(
            [&]
            {
                for (const auto& e : events)
                    inst.pushNote(e);
                out.wrote = inst.process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
            });
    };
    auto bend = plugintest::note(NK::Bend, 3, 60, 0, 0);
    bend.value = 1.0f;
    auto cc = plugintest::note(NK::Cc, 4, 7, 0, 0);
    cc.value = 100.0f;

    SECTION("CLAP dialect: note events with ids, bend as a tuning expression, CC dropped")
    {
        auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.clap");
        auto& fx = plugintest::introspect(*inst);
        fx.reset();
        CHECK(inst->noteDialect() == NoteDialect::Clap);
        auto on = plugintest::note(NK::On, 2, 67, 64, 42);
        on.channel = 3;
        play(*inst, {on, bend, cc});
        CHECK(fx.noteOns == 1);
        CHECK(fx.lastKey == 67);
        CHECK(fx.lastNoteId == 42);
        CHECK(fx.lastChannel == 3);
        CHECK(fx.expressions == 1);
        CHECK(fx.midiCcs == 0);
        CHECK(inst->droppedEvents() == 1);
        play(*inst, {plugintest::note(NK::Off, 0, 67, 0, 42), plugintest::note(NK::AllOff, 1, 60, 0, 0)});
        CHECK(fx.noteOffs == 2); // the note's, then all notes off as a wildcard NOTE_OFF (tails ring)
        CHECK(fx.lastOffKey == -1);
        CHECK(fx.lastOffNoteId == -1);
        CHECK(fx.chokes == 0);
        play(*inst, {plugintest::note(NK::Choke, 0, 60, 0, 0)});
        CHECK(fx.chokes == 1);
        CHECK(fx.lastOffNoteId == -1);
        play(*inst, {plugintest::note(NK::On, 0, 62, 90, 77), plugintest::note(NK::Choke, 4, 62, 0, 77)});
        CHECK(fx.chokes == 2);
        CHECK(fx.lastOffNoteId == 77); // one note choked by its id
        CHECK(fx.lastOffKey == 62);
    }
    SECTION("MIDI dialect: channel messages")
    {
        auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.midi");
        auto& fx = plugintest::introspect(*inst);
        fx.reset();
        CHECK(inst->noteDialect() == NoteDialect::Midi);
        auto on = plugintest::note(NK::On, 0, 48, 100, 5);
        on.channel = 9;
        play(*inst, {on, bend, cc});
        CHECK(fx.midiNoteOns == 1);
        CHECK(fx.lastKey == 48);
        CHECK(fx.lastMidiStatus == 0xb0); // the CC (channel 1) came last
        CHECK(fx.midiBends == 1);
        CHECK(fx.midiCcs == 1);
        CHECK(out.l[0] == Catch::Approx(0.5f * 100.0f / 127.0f));
        play(*inst, {plugintest::note(NK::Off, 0, 48, 0, 5), plugintest::note(NK::AllOff, 1, 60, 0, 0)});
        CHECK(fx.midiNoteOffs == 1);
        CHECK(fx.midiCcs == 2); // all notes off: CC 123 (a release; CC 120 is for chokes)
        CHECK(fx.lastMidiStatus == 0xb0);
        play(*inst, {plugintest::note(NK::Choke, 0, 60, 0, 0)});
        CHECK(fx.midiCcs == 3);
        CHECK(fx.noteOns == 0);
    }
    SECTION("both: notes in CLAP, channel messages in MIDI")
    {
        auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.both");
        auto& fx = plugintest::introspect(*inst);
        fx.reset();
        CHECK(inst->noteDialect() == NoteDialect::Clap);
        CHECK(inst->acceptsMidi());
        play(*inst, {plugintest::note(NK::On, 0, 60, 100, 9), bend, cc});
        CHECK(fx.noteOns == 1);
        CHECK(fx.midiBends == 1);
        CHECK(fx.midiCcs == 1);
        CHECK(fx.expressions == 0);
    }
    SECTION("no note port: nothing is sent")
    {
        auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.nonotes");
        auto& fx = plugintest::introspect(*inst);
        fx.reset();
        CHECK(inst->noteDialect() == NoteDialect::None);
        play(*inst, {plugintest::note(NK::On, 0, 60, 100, 9)});
        CHECK(fx.noteOns == 0);
        CHECK(fx.midiNoteOns == 0);
    }
}

TEST_CASE("clap: host edits as gestures, the plug-in's output events update the value cache", "[plugin][clap][params]")
{
    DsoRegistry reg;
    AudioThread audio;
    auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.clap");
    auto& fx = plugintest::introspect(*inst);
    fx.reset();
    REQUIRE(inst->params().size() == 3);
    CHECK(inst->param(1)->name == "Gain");
    CHECK(inst->param(5)->readOnly());
    CHECK(inst->valueText(1, 0.5) == "x0.5");
    CHECK(inst->valueText(5, 0.25) == "0.25"); // the host's fallback

    CHECK_FALSE(inst->setValue(5, 1.0)); // read-only
    CHECK_FALSE(inst->setValue(99, 1.0));
    REQUIRE(inst->setValue(1, 5.0)); // clamped to the range
    CHECK(inst->value(1) == 2.0);
    REQUIRE(inst->setValue(1, 0.5));
    CHECK(inst->editsPending());
    Block out;
    const auto ctx = context();
    audio.run(
        [&]
        {
            inst->pushNote(plugintest::note(NK::On, 0, 60, 127, 1));
            out.wrote = inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
    CHECK_FALSE(inst->editsPending());
    CHECK(fx.gestures == 4);
    CHECK(fx.paramValues == 2);
    CHECK(out.l[0] == 0.25f); // 0.5 × gain 0.5
    CHECK(inst->value(5) == 0.0);
    inst->idle(0);
    CHECK(inst->value(5) == 1.0); // the plug-in's own Velocity output event

    // Not active: flushed on the main thread at once.
    auto idleOne = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(idleOne);
    REQUIRE(idleOne.value()->setValue(1, 1.5));
    CHECK_FALSE(idleOne.value()->editsPending());
    double v = 0.0;
    const auto* params = static_cast<const clap_plugin_params_t*>(idleOne.value()->extension(CLAP_EXT_PARAMS));
    REQUIRE(params->get_value(idleOne.value()->plugin(), 1, &v));
    CHECK(v == 1.5);
}

TEST_CASE("clap: state saves and loads as binary", "[plugin][clap][state]")
{
    DsoRegistry reg;
    auto a = make(reg, plugintest::behaviourFixture(), "test.synth.clap");
    REQUIRE(a->setValue(1, 1.25)); // not processed yet: the cache holds it, the plug-in not yet
    auto r = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(r);
    auto& b = *r.value();
    REQUIRE(b.setValue(1, 0.75)); // inactive: flushed
    auto bytes = b.saveState();
    REQUIRE(bytes);
    CHECK(bytes.value().size() == 12);
    REQUIRE(a->loadState(bytes.value()));
    CHECK(a->value(1) == 0.75);
    CHECK_FALSE(a->loadState(std::span<const std::byte>()));
    auto other = make(reg, plugintest::effectFixture(), "test.instrument");
    auto params = other->saveState(); // no state extension: the host keeps its parameters (test_params_state)
    REQUIRE(params);
    CHECK(std::string(reinterpret_cast<const char*>(params.value().data()), params.value().size()) ==
          "params-v1:[[42, 25.0]]");
}

TEST_CASE("clap: engine automation (PARAM_VALUE, into the cache) and modulation (PARAM_MOD) from the audio thread",
          "[plugin][clap][params]")
{
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    auto& fx = plugintest::introspect(*h.inst);
    fx.reset();
    plugintest::Block out;
    // A sleeping plug-in wakes for them; frames are kept (sample-accurate automation).
    h.audio.run(
        [&]
        {
            REQUIRE(h.inst->automate(1, 1.5, 12));
            REQUIRE(h.inst->modulate(1, -0.25, 40));
            h.inst->process(h.ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
    CHECK(fx.paramValues == 1);
    CHECK(fx.paramMods == 1);
    CHECK(fx.lastModAmount == -0.25);
    CHECK(fx.lastParamTime == 40);
    CHECK(fx.gestures == 0); // automation is not a user gesture
    h.inst->idle(0);
    CHECK(h.inst->value(1) == 1.5); // the value cache follows automation; modulation is not stored
    while (! h.inst->detach())
        h.block();
    h.audio.run([&] { CHECK_FALSE(h.inst->automate(1, 0.5)); }); // detached: refused
}

TEST_CASE("clap: setValue delivers the param cookie to the plug-in in process (BL-W3-01)", "[plugin][clap][params]")
{
    DsoRegistry reg;
    AudioThread audio;
    auto inst = make(reg, plugintest::behaviourFixture(), "test.synth.clap");
    auto& fx = plugintest::introspect(*inst);
    fx.reset();
    fx.lastParamCookie.store(nullptr);

    const auto* p = inst->param(1);
    REQUIRE(p != nullptr);
    REQUIRE(p->cookie != nullptr);

    REQUIRE(inst->setValue(1, 0.75));
    CHECK(inst->editsPending());

    Block out;
    const auto ctx = context();
    audio.run([&] { out.wrote = inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data()); });

    CHECK(fx.paramValues >= 1);
    CHECK(fx.lastParamCookie.load() == p->cookie);
}

TEST_CASE("clap: pushNote clamps MIDI/CLAP velocities and bounds non-finite expressions (BL-03)",
          "[plugin][clap][events]")
{
    using engine::notes::NoteEvent;
    using engine::notes::NoteKind;
    using plugin::clap::InputEvents;
    using plugin::clap::NoteDialect;
    using plugin::clap::pushNote;

    const auto midiOff = [&](std::uint8_t velocity)
    {
        InputEvents out;
        NoteEvent e{};
        e.kind = NoteKind::Off;
        e.velocity = velocity;
        e.key = 60;
        e.semitones = 0;
        e.frame = 0;
        REQUIRE(pushNote(out, NoteDialect::Midi, 0, e, 64));
        REQUIRE(out.size() == 1);
        const auto* hdr = out.at(0);
        REQUIRE(hdr != nullptr);
        REQUIRE(hdr->type == CLAP_EVENT_MIDI);
        return *reinterpret_cast<const clap_event_midi_t*>(hdr);
    };

    SECTION("MIDI note-off velocity is clamped to 0..127")
    {
        const auto v200 = midiOff(200);
        CHECK(v200.data[0] == 0x80);
        CHECK(v200.data[2] == 127);

        const auto v255 = midiOff(255);
        CHECK(v255.data[0] == 0x80);
        CHECK(v255.data[2] == 127);

        const auto v0 = midiOff(0);
        CHECK(v0.data[0] == 0x80);
        CHECK(v0.data[2] == 0);
    }

    SECTION("MIDI note-on velocity is clamped to 1..127 (a 0 velocity stays a NoteOn)")
    {
        const auto midiOn = [&](std::uint8_t velocity)
        {
            InputEvents out;
            NoteEvent e{};
            e.kind = NoteKind::On;
            e.velocity = velocity;
            e.key = 60;
            e.semitones = 0;
            e.frame = 0;
            REQUIRE(pushNote(out, NoteDialect::Midi, 0, e, 64));
            REQUIRE(out.size() == 1);
            const auto* hdr = out.at(0);
            REQUIRE(hdr != nullptr);
            REQUIRE(hdr->type == CLAP_EVENT_MIDI);
            return *reinterpret_cast<const clap_event_midi_t*>(hdr);
        };

        CHECK(midiOn(0).data[2] == 1);
        CHECK(midiOn(1).data[2] == 1);
        CHECK(midiOn(127).data[2] == 127);
        CHECK(midiOn(200).data[2] == 127);
        CHECK(midiOn(255).data[2] == 127);
        CHECK(midiOn(0).data[0] == 0x90);
    }

    SECTION("CLAP note velocity is normalized and clamped to <= 1.0")
    {
        const auto clapVel = [&](NoteKind kind, std::uint8_t velocity)
        {
            InputEvents out;
            NoteEvent e{};
            e.kind = kind;
            e.velocity = velocity;
            e.semitones = 0;
            e.frame = 0;
            e.noteId = 42;
            REQUIRE(pushNote(out, NoteDialect::Clap, 0, e, 64));
            REQUIRE(out.size() == 1);
            const auto* hdr = out.at(0);
            REQUIRE(hdr != nullptr);
            REQUIRE((hdr->type == CLAP_EVENT_NOTE_ON || hdr->type == CLAP_EVENT_NOTE_OFF));
            clap_event_note_t note{};
            std::memcpy(&note, hdr, sizeof(note));
            return note.velocity;
        };

        const double onVel = clapVel(NoteKind::On, 255);
        CHECK(onVel <= 1.0);
        CHECK(onVel >= 0.0);

        const double offVel = clapVel(NoteKind::Off, 255);
        CHECK(offVel <= 1.0);
        CHECK(offVel >= 0.0);
    }

    SECTION("Bend/Pressure/Cc reject NaN and Inf with bounded finite values")
    {
        const auto nonFinite =
            std::array<double, 3>{std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                                  -std::numeric_limits<double>::infinity()};

        for (const double v : nonFinite)
        {
            // MIDI bend -> 14-bit 0..16383
            {
                InputEvents out;
                NoteEvent e{};
                e.kind = NoteKind::Bend;
                e.value = static_cast<float>(v);
                REQUIRE(pushNote(out, NoteDialect::Midi, 0, e, 64));
                REQUIRE(out.size() == 1);
                const auto& m = *reinterpret_cast<const clap_event_midi_t*>(out.at(0));
                const int bend14 = static_cast<int>(m.data[1]) | (static_cast<int>(m.data[2]) << 7);
                CHECK(bend14 >= 0);
                CHECK(bend14 <= 16383);
            }

            // MIDI pressure -> 0..127
            {
                InputEvents out;
                NoteEvent e{};
                e.kind = NoteKind::Pressure;
                e.value = static_cast<float>(v);
                REQUIRE(pushNote(out, NoteDialect::Midi, 0, e, 64));
                REQUIRE(out.size() == 1);
                const auto& m = *reinterpret_cast<const clap_event_midi_t*>(out.at(0));
                CHECK(m.data[1] <= 127);
            }

            // MIDI CC -> 0..127
            {
                InputEvents out;
                NoteEvent e{};
                e.kind = NoteKind::Cc;
                e.key = 7;
                e.value = static_cast<float>(v);
                REQUIRE(pushNote(out, NoteDialect::Midi, 0, e, 64));
                REQUIRE(out.size() == 1);
                const auto& m = *reinterpret_cast<const clap_event_midi_t*>(out.at(0));
                CHECK(m.data[2] <= 127);
            }

            // CLAP bend/pressure expressions -> finite and bounded
            {
                InputEvents out;
                NoteEvent e{};
                e.kind = NoteKind::Bend;
                e.value = static_cast<float>(v);
                REQUIRE(pushNote(out, NoteDialect::Clap, 0, e, 64));
                REQUIRE(out.size() == 1);
                clap_event_note_expression_t x{};
                std::memcpy(&x, out.at(0), sizeof(x));
                CHECK(std::isfinite(x.value));
            }

            {
                InputEvents out;
                NoteEvent e{};
                e.kind = NoteKind::Pressure;
                e.value = static_cast<float>(v);
                REQUIRE(pushNote(out, NoteDialect::Clap, 0, e, 64));
                REQUIRE(out.size() == 1);
                clap_event_note_expression_t x{};
                std::memcpy(&x, out.at(0), sizeof(x));
                CHECK(std::isfinite(x.value));
                CHECK(x.value >= 0.0);
                CHECK(x.value <= 1.0);
            }
        }
    }
}
