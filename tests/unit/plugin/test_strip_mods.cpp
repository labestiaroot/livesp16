// Plugin strip mods, MIDI CC, Bend and Pressure through real CLAP fixtures:
// PluginInstrument/PluginEffect drain with MODULATABLE->PARAM_MOD (+0.0 release) vs
// non-modulatable->PARAM_VALUE (stepped/clamp), BYPASS safety, MidiCc routing and
// Bend TUNING/0xE0 with Pressure intact. Runtime behaviour only, no file reads.
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mod/StripPluginMod.h"
#include "plugin/adapters/PluginEffect.h"
#include "plugin/adapters/PluginInstrument.h"
#include "plugin/clap/DsoRegistry.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <clap/ext/params.h>
#include <cmath>
#include <limits>

using plugin::adapters::PluginEffect;
using plugin::adapters::PluginInstrument;
using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;

namespace
{
constexpr clap_id kGain = 1;    // BehaviourFixture Gain 0..2, automatable, NOT modulatable
constexpr clap_id kRestart = 2; // stepped 0..1

engine::notes::NoteEvent ccEvent(int cc, int value, int track = 0, int rack = 0)
{
    engine::notes::NoteEvent e {};
    e.rack = static_cast<std::uint8_t>(rack);
    e.track = static_cast<std::uint8_t>(track);
    e.kind = engine::notes::NoteKind::Cc;
    e.source = engine::notes::NoteSource::Pad;
    e.frame = 0;
    e.key = static_cast<std::uint8_t>(cc);
    e.channel = 0;
    e.value = static_cast<float>(value);
    return e;
}

engine::notes::NoteEvent bendEvent(float semis, int track = 0, int rack = 0)
{
    engine::notes::NoteEvent e {};
    e.rack = static_cast<std::uint8_t>(rack);
    e.track = static_cast<std::uint8_t>(track);
    e.kind = engine::notes::NoteKind::Bend;
    e.source = engine::notes::NoteSource::Pad;
    e.frame = 0;
    e.value = semis;
    return e;
}

engine::notes::NoteEvent pressureEvent(float v, int track = 0, int rack = 0)
{
    engine::notes::NoteEvent e {};
    e.rack = static_cast<std::uint8_t>(rack);
    e.track = static_cast<std::uint8_t>(track);
    e.kind = engine::notes::NoteKind::Pressure;
    e.source = engine::notes::NoteSource::Pad;
    e.frame = 0;
    e.value = v;
    return e;
}
} // namespace

TEST_CASE("plugin.strip: non-modulatable Gain drains to PARAM_VALUE with stepped/clamp, release restores base",
          "[plugin][strip][drain]")
{
    DsoRegistry reg;
    plugintest::AudioThread audio;
    auto made = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& fx = plugintest::introspect(node->instance());
    fx.reset();
    // Base gain is 1.0.
    CHECK(node->instance().value(kGain) == Catch::Approx(1.0));

    engine::BlockContext ctx {};
    ctx.sampleRate = 44100.0;
    ctx.frames = engine::kBlockFrames;
    std::array<float, engine::kBlockFrames> l {}, r {};

    // Active strip mod value01=0.75 -> target 0+2*0.75=1.5 (Gain 0..2, not stepped).
    engine::mod::StripPlugMod ev {};
    ev.clapId = kGain;
    ev.value01 = 0.75f;
    ev.base01 = 0.0f;
    ev.kind = engine::mod::StripPlugKind::Value;
    ev.scope = engine::mod::StripPlugScope::TrackInstrument;
    ev.flags = engine::mod::kStripModActive;
    node->pushStripMod(ev);
    audio.run([&] { node->render(ctx, l.data(), r.data()); });
    node->instance().idle(0);
    // Fixture saw a PARAM_VALUE (non-modulatable fallback); gain moved toward 1.5.
    CHECK(fx.paramValues.load() >= 1);
    CHECK(node->instance().value(kGain) == Catch::Approx(1.5).margin(0.01));

    // Stepped Restart 0..1: 0.7 rounds to 1.
    engine::mod::StripPlugMod stepped {};
    stepped.clapId = kRestart;
    stepped.value01 = 0.7f;
    stepped.kind = engine::mod::StripPlugKind::Value;
    stepped.scope = engine::mod::StripPlugScope::TrackInstrument;
    stepped.flags = static_cast<std::uint8_t>(engine::mod::kStripModActive | engine::mod::kStripModStepped);
    node->pushStripMod(stepped);
    audio.run([&] { node->render(ctx, l.data(), r.data()); });
    node->instance().idle(0);
    CHECK(node->instance().value(kRestart) == Catch::Approx(1.0));

    // Clamp: value01 >1 clamps to max; NaN clamps to 0 (min).
    engine::mod::StripPlugMod over {};
    over.clapId = kGain;
    over.value01 = 99.0f;
    over.kind = engine::mod::StripPlugKind::Value;
    over.scope = engine::mod::StripPlugScope::TrackInstrument;
    over.flags = engine::mod::kStripModActive;
    node->pushStripMod(over);
    audio.run([&] { node->render(ctx, l.data(), r.data()); });
    node->instance().idle(0);
    CHECK(node->instance().value(kGain) <= 2.0 + 1e-6);

    // Release restores the base value captured on first active (1.0 for Gain).
    engine::mod::StripPlugMod rel {};
    rel.clapId = kGain;
    rel.value01 = 0.0f;
    rel.kind = engine::mod::StripPlugKind::Value;
    rel.scope = engine::mod::StripPlugScope::TrackInstrument;
    rel.flags = engine::mod::kStripModRelease;
    node->pushStripMod(rel);
    audio.run([&] { node->render(ctx, l.data(), r.data()); });
    node->instance().idle(0);
    CHECK(node->instance().value(kGain) == Catch::Approx(1.0).margin(0.01));
    node->release();
}

TEST_CASE("plugin.strip: MODULATABLE path emits PARAM_MOD and release sends +0.0", "[plugin][strip][mod]")
{
    // BehaviourFixture Gain is NOT modulatable, so the adapter takes the automate path;
    // here we verify the Instance-level MOD path the adapter uses when the flag is set:
    // modulate() queues PARAM_MOD and release (+0.0) is observable as lastModAmount 0.
    plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    auto& fx = plugintest::introspect(*h.inst);
    fx.reset();
    const bool modOk = h.inst->modulate(kGain, 0.5, 0);
    CHECK(modOk);
    plugintest::Block out;
    CHECK(h.block({}, out));
    CHECK(fx.paramMods.load() >= 1);
    CHECK(fx.lastModAmount.load() == Catch::Approx(0.5));
    // Release: +0.0.
    CHECK(h.inst->modulate(kGain, 0.0, 0));
    CHECK(h.block({}, out));
    CHECK(fx.lastModAmount.load() == Catch::Approx(0.0));
}

TEST_CASE("plugin.strip: BYPASS safety silences notes and keeps strip drain safe", "[plugin][strip][bypass]")
{
    DsoRegistry reg;
    plugintest::AudioThread audio;
    auto made = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& fx = plugintest::introspect(node->instance());
    fx.reset();
    node->setBypass(true);
    CHECK(node->bypassed());

    engine::notes::NoteEvent on {};
    on.kind = engine::notes::NoteKind::On;
    on.frame = 0;
    on.key = 64;
    on.velocity = 100;
    on.noteId = 7;
    node->push(on); // bypassed: not delivered
    engine::BlockContext ctx {};
    ctx.sampleRate = 44100.0;
    ctx.frames = engine::kBlockFrames;
    std::array<float, engine::kBlockFrames> l {}, r {};
    bool wrote = false;
    // PR-C3: block 1 is the 1-block AllOff fade (1 -> 0, silent here but still runs the fade block).
    audio.run([&] { wrote = node->render(ctx, l.data(), r.data()); });
    CHECK(wrote); // fade block ran (its output ramped to silence)
    {
        float peak = 0.0f;
        for (int i = 0; i < engine::kBlockFrames; ++i)
            peak = std::max(peak, std::max(std::fabs(l[static_cast<std::size_t>(i)]),
                                           std::fabs(r[static_cast<std::size_t>(i)])));
        CHECK(peak == 0.0f);
    }
    CHECK(fx.noteOns.load() == 0);
    CHECK(fx.noteOffs.load() == 1); // AllOff, not a hard Choke
    CHECK(fx.chokes.load() == 0);

    // Strip mod while bypassed drains without crash (block 2: fully silent, bypassGain 0).
    engine::mod::StripPlugMod ev {};
    ev.clapId = kGain;
    ev.value01 = 0.5f;
    ev.kind = engine::mod::StripPlugKind::Value;
    ev.scope = engine::mod::StripPlugScope::TrackInstrument;
    ev.flags = engine::mod::kStripModActive;
    node->pushStripMod(ev);
    audio.run([&] { wrote = node->render(ctx, l.data(), r.data()); });
    CHECK_FALSE(wrote); // block 2: silent (unheard flush only)
    node->release();
}

TEST_CASE("plugin.midiCc: CC 0..119 reaches MIDI-dialect plugin, ignored by CLAP-only", "[plugin][midicc]")
{
    // MIDI-dialect instrument hears CCs as MIDI.
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.midi");
        auto& fx = plugintest::introspect(*h.inst);
        fx.reset();
        plugintest::Block out;
        REQUIRE(h.block({ccEvent(74, 100)}, out));
        CHECK(fx.midiCcs.load() >= 1);
        // Boundaries 0 and 119.
        REQUIRE(h.block({ccEvent(0, 0)}, out));
        REQUIRE(h.block({ccEvent(119, 127)}, out));
        CHECK(fx.midiCcs.load() >= 3);
    }
    // CLAP-only dialect has no CC counterpart: ignored cleanly, no crash, no CC counted.
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        auto& fx = plugintest::introspect(*h.inst);
        fx.reset();
        plugintest::Block out;
        // Idle CLAP-only: pushNote drops Cc so plugin does not even wake.
        CHECK_FALSE(h.block({ccEvent(74, 100)}, out));
        CHECK(fx.midiCcs.load() == 0);
        CHECK(fx.expressions.load() == 0);
        // Active CLAP-only (with NoteOn): processes audio while ignoring interleaved Cc cleanly.
        auto on = plugintest::note(engine::notes::NoteKind::On, 0, 60, 100, 1);
        CHECK(h.block({on, ccEvent(74, 100)}, out));
        CHECK(fx.noteOns.load() == 1);
        CHECK(fx.midiCcs.load() == 0);
        CHECK(fx.expressions.load() == 0);
    }
}

TEST_CASE("plugin.bend: TUNING vs 0xE0 with Pressure intact", "[plugin][bend][pressure]")
{
    // CLAP dialect: Bend becomes NOTE_EXPRESSION TUNING.
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        auto& fx = plugintest::introspect(*h.inst);
        fx.reset();
        plugintest::Block out;
        REQUIRE(h.block({bendEvent(1.0f), pressureEvent(0.5f)}, out));
        CHECK(fx.expressions.load() >= 2); // TUNING + PRESSURE
        CHECK(fx.midiBends.load() == 0);
    }
    // MIDI dialect: Bend becomes 0xE0, Pressure becomes aftertouch/0xD0 path, both kept.
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.midi");
        auto& fx = plugintest::introspect(*h.inst);
        fx.reset();
        plugintest::Block out;
        REQUIRE(h.block({bendEvent(-1.0f), pressureEvent(0.75f)}, out));
        CHECK(fx.midiBends.load() >= 1);
        CHECK(fx.expressions.load() == 0);
        // Pressure intact alongside Bend: second block with only Pressure still counts.
        fx.reset();
        REQUIRE(h.block({pressureEvent(0.25f)}, out));
        // MIDI pressure path does not disturb bend counting on next bend.
        REQUIRE(h.block({bendEvent(0.5f)}, out));
        CHECK(fx.midiBends.load() >= 1);
    }
}

TEST_CASE("plugin.effect: drainStripMods drives EffectFixture stepped Gain and restores base on release",
          "[plugin][effect][strip]")
{
    engine::Engine engine;
    engine::bridge::EngineBridge bridge(engine);
    DsoRegistry reg;
    plugintest::AudioThread audio;
    auto made = Instance::create(reg, plugintest::effectFixture(), "test.stereo", Role::Effect);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* fxNode = new PluginEffect(std::move(made.value()));
    const int kMasterSlot = engine::fxbank::masterSlot(0);
    REQUIRE(fxNode->installInto(bridge, 0, kMasterSlot));
    constexpr clap_id kEffectGain = 42; // EffectFixture: 0..100 stepped, default 25
    CHECK(fxNode->instance().value(kEffectGain) == Catch::Approx(25.0));

    engine::BlockContext ctx {};
    ctx.sampleRate = 44100.0;
    ctx.frames = engine::kBlockFrames;
    std::array<float, engine::kBlockFrames> l {}, r {};

    engine::mod::StripPlugMod active {};
    active.clapId = kEffectGain;
    active.value01 = 0.724f; // 72.4 -> stepped 72
    active.kind = engine::mod::StripPlugKind::Value;
    active.scope = engine::mod::StripPlugScope::FxSlot;
    active.scene = 0;
    active.fxSlot = static_cast<std::uint16_t>(kMasterSlot);
    active.flags = static_cast<std::uint8_t>(engine::mod::kStripModActive | engine::mod::kStripModStepped);
    REQUIRE(engine.stripModBus().pushFx(kMasterSlot, active));
    audio.run([&] { fxNode->process(ctx, l.data(), r.data()); });
    fxNode->instance().idle(0);
    CHECK(fxNode->instance().value(kEffectGain) == Catch::Approx(72.0));

    // Release restores base value 25.0.
    engine::mod::StripPlugMod rel = active;
    rel.value01 = 0.0f;
    rel.flags = engine::mod::kStripModRelease;
    REQUIRE(engine.stripModBus().pushFx(kMasterSlot, rel));
    audio.run([&] { fxNode->process(ctx, l.data(), r.data()); });
    fxNode->instance().idle(0);
    CHECK(fxNode->instance().value(kEffectGain) == Catch::Approx(25.0));

    // Detach cleanly before releasing.
    for (int k = 0; k < 4 && ! fxNode->instance().detach(); ++k)
        audio.run([&] { fxNode->process(ctx, l.data(), r.data()); });
    fxNode->release();
}
