// The sp16plugins rules (SPEC 0.2) the host's CLAP layer keeps, one by one on the behaviour fixture: where notes go
// (4.1), note ids (4.4), wildcards and the two STOPs (4.5), gestures across a restart (6.4), the TAIL status's
// infinite tail (11.3) and what wakes a sleeping plug-in (11.5). The others are tested where their code lives: search
// order (2.3) in test_clap_scanner, the mono input (3.5) in test_clap_instance, params-v1 (7.2) in test_params_state,
// presets that name no plug-in (8.1) in test_presets; test_sp16plugins_conformance runs the kit's conformance plug-in
// through the whole host.
#include "PluginTestUtil.h"
#include "plugin/adapters/PluginInstrument.h"

#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <clap/factory/preset-discovery.h>

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::NoteDialect;
using plugin::clap::Role;
using plugintest::AudioThread;
using plugintest::Block;
using NK = engine::notes::NoteKind;

namespace
{
constexpr clap_id kGain = 1;    // the behaviour fixture's parameters
constexpr clap_id kRestart = 2; // ≥ 0.5: the fixture calls request_restart from process()

struct Rig
{
    DsoRegistry reg;
    AudioThread audio;
    std::unique_ptr<Instance> inst;
    FixtureIntrospect* fx = nullptr;
    engine::BlockContext ctx {};
    Block out;

    explicit Rig(const char* id = "test.synth.clap", int statusMode = 0)
    {
        auto r = Instance::create(reg, plugintest::behaviourFixture(), id, Role::Instrument);
        REQUIRE(r);
        inst = std::move(r.value());
        fx = &plugintest::introspect(*inst);
        fx->reset();
        fx->statusMode = statusMode;
        fx->releaseFrames = 0;
        REQUIRE(inst->activate(44100.0));
    }
    bool block(std::initializer_list<engine::notes::NoteEvent> events = {})
    {
        out = Block {};
        audio.run([&] {
            for (const auto& e : events)
                inst->pushNote(e);
            out.wrote = inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
        });
        return out.wrote;
    }
};
} // namespace

TEST_CASE("sp16plugins 4.1: notes go to the first port with the CLAP dialect, whatever it prefers",
          "[plugin][sp16plugins][notes]")
{
    SECTION("CLAP and MIDI, MIDI preferred: CLAP events")
    {
        Rig rig("test.synth.midipref");
        CHECK(rig.inst->noteDialect() == NoteDialect::Clap);
        rig.block({plugintest::note(NK::On, 0, 60, 100, 1)});
        CHECK(rig.fx->noteOns == 1);
        CHECK(rig.fx->midiNoteOns == 0);
        CHECK(rig.fx->lastNotePort == 0);
    }
    SECTION("port 0 MIDI only, port 1 CLAP: CLAP events on port 1")
    {
        Rig rig("test.synth.port2");
        CHECK(rig.inst->noteDialect() == NoteDialect::Clap);
        rig.block({plugintest::note(NK::On, 0, 60, 100, 1)});
        CHECK(rig.fx->noteOns == 1);
        CHECK(rig.fx->midiNoteOns == 0);
        CHECK(rig.fx->lastNotePort == 1);
        rig.block({plugintest::note(NK::Off, 0, 60, 0, 1)});
        CHECK(rig.fx->lastOffPort == 1);
    }
    SECTION("MIDI only: MIDI 1.0 on that port")
    {
        Rig rig("test.synth.midi");
        CHECK(rig.inst->noteDialect() == NoteDialect::Midi);
        rig.block({plugintest::note(NK::On, 0, 60, 100, 1)});
        CHECK(rig.fx->midiNoteOns == 1);
        CHECK(rig.fx->lastNotePort == 0);
    }
}

TEST_CASE("sp16plugins 4.4 / 4.5: a note that names no id is -1; wildcards are -1 throughout",
          "[plugin][sp16plugins][notes]")
{
    Rig rig("test.synth.port2"); // notes on port 1: a wildcard still names port -1
    const auto& fx = *rig.fx;

    // The engine's "no note" (kNoNote, 0) is CLAP's -1, never id 0.
    rig.block({plugintest::note(NK::On, 0, 60, 100, engine::notes::kNoNote)});
    CHECK(fx.lastNoteId == -1);
    rig.block({plugintest::note(NK::Off, 0, 60, 0, engine::notes::kNoNote)});
    CHECK(fx.lastOffNoteId == -1);
    CHECK(fx.lastOffKey == 60);
    CHECK(fx.lastOffPort == 1); // an off of every note of its key: on the note's port
    rig.block({plugintest::note(NK::On, 0, 62, 100, 7)});
    CHECK(fx.lastNoteId == 7);
    rig.block({plugintest::note(NK::Off, 0, 62, 0, 7)});
    CHECK(fx.lastOffNoteId == 7);

    // All notes off: a NOTE_OFF wildcard; a choke of every note: a NOTE_CHOKE wildcard.
    rig.block({plugintest::note(NK::On, 0, 64, 100, 8), plugintest::note(NK::AllOff, 1, 60, 0, 0)});
    CHECK(fx.noteOffs == 3);
    CHECK((fx.lastOffPort == -1 && fx.lastOffChannel == -1 && fx.lastOffKey == -1 && fx.lastOffNoteId == -1));
    rig.block({plugintest::note(NK::On, 0, 64, 100, 9), plugintest::note(NK::Choke, 1, 64, 0, engine::notes::kNoNote)});
    CHECK(fx.chokes == 1);
    CHECK((fx.lastOffPort == -1 && fx.lastOffChannel == -1 && fx.lastOffKey == -1 && fx.lastOffNoteId == -1));
}

TEST_CASE("sp16plugins 4.5: the first STOP releases every note, the second chokes them",
          "[plugin][sp16plugins][notes]")
{
    DsoRegistry reg;
    AudioThread audio;
    auto r = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(r);
    auto& fx = plugintest::introspect(*r.value());
    fx.reset();
    fx.releaseFrames = 6400; // a long release: the plug-in keeps processing between the two STOPs
    REQUIRE(r.value()->activate(44100.0));
    auto* node = new plugin::adapters::PluginInstrument(std::move(r.value()));
    engine::BlockContext ctx {};
    Block out;
    const auto block = [&](std::initializer_list<engine::notes::NoteEvent> events = {}) {
        audio.run([&] {
            for (const auto& e : events)
                node->push(e);
            out.wrote = node->render(ctx, out.l.data(), out.r.data());
        });
    };

    ctx.playing = ctx.startedThisBlock = true;
    block({plugintest::note(NK::On, 0, 60, 100, 1)});
    ctx.startedThisBlock = false;
    block();
    CHECK(fx.noteOffs == 0);

    ctx.playing = false;
    ctx.stoppedThisBlock = true; // STOP
    block();
    CHECK(fx.noteOffs == 1);
    CHECK((fx.lastOffKey == -1 && fx.lastOffNoteId == -1 && fx.lastOffPort == -1)); // a wildcard: tails ring
    CHECK(fx.chokes == 0);
    ctx.stoppedThisBlock = false;
    block();
    CHECK(fx.noteOffs == 1); // once

    ctx.hardStopThisBlock = true; // STOP again
    block();
    CHECK(fx.chokes == 1);
    CHECK((fx.lastOffKey == -1 && fx.lastOffNoteId == -1 && fx.lastOffPort == -1));
    ctx.hardStopThisBlock = false;
    block();
    CHECK(fx.chokes == 1);
    CHECK(node->instance().hostThreadViolations() == 0);
    node->release();
}

TEST_CASE("sp16plugins 6.4: a gesture open across a restart is begun again, its end is not unmatched",
          "[plugin][sp16plugins][params][restart]")
{
    Rig rig;
    REQUIRE(rig.inst->beginEdit(kGain));
    REQUIRE(rig.inst->edit(kGain, 0.5));
    rig.block({plugintest::note(NK::On, 0, 60, 100, 1)}); // GESTURE_BEGIN, the value
    CHECK(rig.fx->gestures == 1);

    REQUIRE(rig.inst->setValue(kRestart, 1.0)); // a gesture of its own; the plug-in asks for a restart
    rig.block();
    CHECK(rig.fx->gestures == 3);
    rig.inst->idle(0);
    REQUIRE(rig.inst->restartPending());
    rig.block();
    rig.inst->idle(1);
    REQUIRE(rig.inst->restarts() == 1);

    REQUIRE(rig.inst->edit(kGain, 0.75));
    REQUIRE(rig.inst->endEdit(kGain));
    rig.block();
    CHECK(rig.fx->gestures == 5); // GESTURE_BEGIN again in the new activation, then its GESTURE_END
    CHECK(rig.fx->unmatchedGestureEnds == 0);

    // A gesture that ended before the restart is not begun again.
    REQUIRE(rig.inst->setValue(kRestart, 0.0));
    rig.block();
    CHECK(rig.fx->gestures == 7);
    rig.inst->requestRestart();
    rig.inst->idle(0);
    rig.block();
    rig.inst->idle(1);
    REQUIRE(rig.inst->restarts() == 2);
    rig.block({plugintest::note(NK::On, 0, 60, 100, 2)});
    CHECK(rig.fx->gestures == 7);
    CHECK(rig.fx->unmatchedGestureEnds == 0);
}

TEST_CASE("sp16plugins 11.3: a TAIL of INT32_MAX frames or more never ends", "[plugin][sp16plugins][tail]")
{
    for (const std::uint32_t tail : {static_cast<std::uint32_t>(INT32_MAX), static_cast<std::uint32_t>(INT32_MAX) + 1u,
                                     UINT32_MAX})
    {
        CAPTURE(tail);
        Rig rig("test.synth.clap", 2);
        rig.fx->tail = tail;
        rig.block({plugintest::note(NK::On, 0, 60, 100, 1)});
        rig.block({plugintest::note(NK::Off, 0, 60, 0, 1)});
        for (int k = 0; k < 200; ++k)
            rig.block();
        CHECK(rig.inst->processingNow());
    }
    Rig rig("test.synth.clap", 2);
    rig.fx->tail = 640; // 10 blocks
    rig.block({plugintest::note(NK::On, 0, 60, 100, 1)});
    rig.block({plugintest::note(NK::Off, 0, 60, 0, 1)});
    for (int k = 0; k < 10; ++k)
        rig.block();
    CHECK_FALSE(rig.inst->processingNow());
}

TEST_CASE("sp16plugins 11.5: the transport starting and a state or preset load wake a sleeping plug-in",
          "[plugin][sp16plugins][tail]")
{
    Rig rig("test.synth.clap", 3); // SLEEP: asleep as soon as nothing is held
    rig.block({plugintest::note(NK::On, 0, 60, 100, 1)});
    rig.block({plugintest::note(NK::Off, 0, 60, 0, 1)});
    REQUIRE_FALSE(rig.inst->processingNow());
    const int starts = rig.fx->starts;

    rig.ctx.playing = true;
    rig.block();
    CHECK(rig.fx->starts == starts); // playing, not starting: still asleep
    rig.ctx.playing = rig.ctx.startedThisBlock = false;
    rig.block();
    rig.ctx.playing = rig.ctx.startedThisBlock = true;
    rig.block();
    CHECK(rig.fx->starts == starts + 1);
    CHECK(rig.fx->lastPlaying);
    CHECK_FALSE(rig.inst->processingNow()); // SLEEP again
    rig.ctx.startedThisBlock = false;

    // A preset load.
    const std::string preset = base::os::tempDirectory() + "/sp16plugins-rules-" +
                               std::to_string(base::os::processId()) + ".preset";
    std::ofstream(preset) << "gain=0.5\n";
    REQUIRE(rig.inst->loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_FILE, preset, ""));
    rig.block();
    CHECK(rig.fx->starts == starts + 2);
    std::filesystem::remove(preset);

    // A state load.
    auto state = rig.inst->saveState();
    REQUIRE(state);
    REQUIRE(rig.inst->loadState(state.value()));
    rig.block();
    CHECK(rig.fx->starts == starts + 3);
    rig.block();
    CHECK(rig.fx->starts == starts + 3); // asleep until the next wake
    CHECK(rig.fx->wrongThread == 0);
}
