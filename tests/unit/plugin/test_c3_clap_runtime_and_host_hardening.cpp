// PR-C3 runtime, adapter and host-lifecycle hardening: executable behavioural checks for
// InstanceProcess OOB clamp, CLAP_PROCESS_ERROR + flushInstead guards, the transient busyTries
// backoff of PluginTracks / PluginFxSlots (unbricked slot), and PluginInstrument bypass fade parity.
// Runtime behaviour only: no source-text inspection, no static-string checks.
#include "PluginTestUtil.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxProcessor.h"
#include "fx/effects/Plugin.h"
#include "plugin/adapters/PluginInstrument.h"
#include "plugin/host/PluginFxSlots.h"
#include "plugin/host/PluginTracks.h"

#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using plugin::adapters::PluginInstrument;
using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using NK = engine::notes::NoteKind;

namespace
{
constexpr int kTrack = 5;

std::unique_ptr<Instance> makeInst(DsoRegistry& reg, const std::string& path, const char* id, Role role)
{
    auto r = Instance::create(reg, path, id, role);
    REQUIRE(r);
    return std::move(r.value());
}

struct TrackRig
{
    plugintest::AudioThread audio;
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;

    TrackRig()
    {
        e->prepare(engine::EngineConfig {});
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
        for (int s = 0; s < base::kScenes; ++s)
            e->router().setTrackParam(s, kTrack, engine::notes::TrackField::Type,
                                      static_cast<float>(model::TrackType::Plugin));
    }
    void block()
    {
        std::array<float*, engine::Engine::kOutputs> outs {};
        std::vector<float> l(static_cast<std::size_t>(engine::kBlockFrames));
        std::vector<float> r(static_cast<std::size_t>(engine::kBlockFrames));
        outs[0] = l.data();
        outs[1] = r.data();
        engine::AudioIO io;
        io.out = outs.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        audio.run([&] { e->process(io); });
    }
};
} // namespace

TEST_CASE("c3: InstanceProcess clamps OOB frames without reading past the buffer", "[plugin][c3]")
{
    [[maybe_unused]] const std::size_t rtBefore = base::rt::violationCount();
    DsoRegistry reg;
    plugintest::AudioThread audio;
    auto inst = makeInst(reg, plugintest::effectFixture(), "test.stereo", Role::Effect);
    REQUIRE(inst->activate(44100.0));

    // Buffers strictly sized to maxFrames_ (64): a larger ctx.frames must clamp, never overrun (ASan-clean).
    std::array<float, engine::kBlockFrames> inL {}, inR {}, outL {}, outR {};
    inL.fill(0.5f);
    inR.fill(0.5f);
    engine::BlockContext ctx {};
    ctx.frames = engine::kBlockFrames + 32;

    bool wrote = false;
    audio.run([&] { wrote = inst->process(ctx, inL.data(), inR.data(), outL.data(), outR.data()); });
    CHECK(wrote); // clamped to 64 frames, effect ran
    {
        float peak = 0.0f;
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            const float l = outL[static_cast<std::size_t>(i)];
            const float rr = outR[static_cast<std::size_t>(i)];
            CHECK(std::isfinite(l));
            CHECK(std::isfinite(rr));
            peak = std::max(peak, std::max(std::fabs(l), std::fabs(rr)));
        }
        // Stereo gain 25/100 on 0.5 input -> 0.125 output.
        CHECK(peak > 0.05f);
        CHECK(peak < 0.25f);
    }

    // Huge frame count clamps the same way (no UB, finite output).
    outL.fill(0.0f);
    outR.fill(0.0f);
    ctx.frames = 1000000;
    audio.run([&] { wrote = inst->process(ctx, inL.data(), inR.data(), outL.data(), outR.data()); });
    CHECK(wrote);
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        CHECK(std::isfinite(outL[static_cast<std::size_t>(i)]));
        CHECK(std::isfinite(outR[static_cast<std::size_t>(i)]));
    }

    // M-C-05: silent() must clamp before reading — zero prefix + non-zero tail past maxFrames_.
    // A correct clamp sees only silence (sleeps); an unclamped read would see the 0.5f tail and wake.
    {
        constexpr std::size_t kTail = 32u;
        constexpr std::size_t kPadded = static_cast<std::size_t>(engine::kBlockFrames) + kTail;
        std::array<float, kPadded> paddedL {};
        std::array<float, kPadded> paddedR {};
        paddedL.fill(0.0f);
        paddedR.fill(0.0f);
        for (std::size_t i = static_cast<std::size_t>(engine::kBlockFrames); i < kPadded; ++i)
        {
            paddedL[i] = 0.5f;
            paddedR[i] = 0.5f;
        }
        std::array<float, engine::kBlockFrames> idleOutL {};
        std::array<float, engine::kBlockFrames> idleOutR {};
        idleOutL.fill(0.0f);
        idleOutR.fill(0.0f);
        auto idleInst = makeInst(reg, plugintest::effectFixture(), "test.stereo", Role::Effect);
        REQUIRE(idleInst->activate(44100.0));
        engine::BlockContext wakeCtx {};
        wakeCtx.frames = engine::kBlockFrames + 32;
        bool woken = true;
        audio.run([&] {
            woken = idleInst->process(wakeCtx, paddedL.data(), paddedR.data(), idleOutL.data(),
                                      idleOutR.data());
        });
        CHECK_FALSE(woken);
        CHECK_FALSE(idleInst->processingNow());
        CHECK(idleInst->hostThreadViolations() == 0u);
    }

    // Non-positive frames: silent no-op, buffers untouched.
    outL.fill(0.0f);
    outR.fill(0.0f);
    ctx.frames = 0;
    audio.run([&] { wrote = inst->process(ctx, inL.data(), inR.data(), outL.data(), outR.data()); });
    CHECK_FALSE(wrote);
    ctx.frames = -8;
    audio.run([&] { wrote = inst->process(ctx, inL.data(), inR.data(), outL.data(), outR.data()); });
    CHECK_FALSE(wrote);
    CHECK(inst->hostThreadViolations() == 0u);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}

TEST_CASE("c3: CLAP_PROCESS_ERROR requests restart and stops cleanly; flushInstead is a safe no-op",
          "[plugin][c3]")
{
    [[maybe_unused]] const std::size_t rtBefore = base::rt::violationCount();
    SECTION("error: silent input with queued edits returns ERROR -> restart + stop")
    {
        DsoRegistry reg;
        plugintest::AudioThread audio;
        auto inst = makeInst(reg, plugintest::effectFixture(), "test.stereo", Role::Effect);
        REQUIRE(inst->activate(44100.0));
        CHECK(inst->processErrors() == 0u);
        CHECK_FALSE(inst->restartPending());

        // Silent input alone sleeps (no plugin call). Queued edits wake it with a constant (silent)
        // input, which the stereo fixture reports as CLAP_PROCESS_ERROR.
        REQUIRE(inst->setValue(42, 50.0));
        std::array<float, engine::kBlockFrames> inL {}, inR {}, outL {}, outR {};
        engine::BlockContext ctx {};
        bool wrote = true;
        audio.run([&] { wrote = inst->process(ctx, inL.data(), inR.data(), outL.data(), outR.data()); });
        CHECK_FALSE(wrote); // ERROR skips the copy
        CHECK(inst->processErrors() == 1u);
        CHECK(inst->restartPending());
        CHECK_FALSE(inst->processingNow());

        // The restart is honoured by idle(): deactivate / re-activate, still usable afterwards.
        inst->idle(0);
        CHECK_FALSE(inst->restartPending());
        CHECK(inst->restarts() == 1u);
        CHECK(inst->active());
        CHECK(inst->hostThreadViolations() == 0u);

        // Audible again after the restart.
        inL.fill(0.5f);
        inR.fill(0.5f);
        audio.run([&] { wrote = inst->process(ctx, inL.data(), inR.data(), outL.data(), outR.data()); });
        CHECK(wrote);
        CHECK(inst->processErrors() == 1u); // no new error
    }
    SECTION("flushInstead guard: inactive and detached instances are safe no-ops")
    {
        DsoRegistry reg;
        plugintest::AudioThread audio;
        engine::BlockContext ctx {};
        std::array<float, engine::kBlockFrames> outL {}, outR {};

        // Never activated: process is a silent no-op (no plugin call, no violations).
        {
            auto inst = makeInst(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
            CHECK_FALSE(inst->active());
            auto& fx = plugintest::introspect(*inst);
            const int processesBefore = fx.processes.load();
            bool wrote = true;
            audio.run([&] { wrote = inst->process(ctx, nullptr, nullptr, outL.data(), outR.data()); });
            CHECK_FALSE(wrote);
            CHECK(fx.processes.load() == processesBefore);
            CHECK(inst->hostThreadViolations() == 0u);
            CHECK(inst->processErrors() == 0u);
            CHECK_FALSE(inst->restartPending());
        }
        // Activated then detached: process drops events safely, takes no edits path that could touch audio.
        {
            auto inst = makeInst(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
            REQUIRE(inst->activate(44100.0));
            REQUIRE(inst->detach()); // Idle -> Detached at once
            auto& fx = plugintest::introspect(*inst);
            const int processesBefore = fx.processes.load();
            REQUIRE(inst->setValue(1, 1.5)); // queued while detached
            bool wrote = true;
            audio.run([&] { wrote = inst->process(ctx, nullptr, nullptr, outL.data(), outR.data()); });
            CHECK_FALSE(wrote);
            CHECK(fx.processes.load() == processesBefore);
            CHECK(inst->hostThreadViolations() == 0u);
            inst->attach();
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}

TEST_CASE("c3: PluginTracks transient busy backoff never bricks and recovers to live", "[plugin][c3]")
{
    DsoRegistry reg;
    TrackRig rig;
    plugin::host::PluginTracks tracks(reg, *rig.bridge, 44100.0);
    const std::string synth = plugintest::behaviourFixture();

    // Fill the bridge install queue so bringUp() sees transient backpressure.
    int filled = 0;
    for (int i = 0; i < 6000; ++i)
    {
        if (! rig.bridge->installRaw(engine::bridge::InstallKind::Instrument, 15, 15, nullptr, nullptr))
            break;
        ++filled;
    }
    CHECK(filled > 3000);

    REQUIRE(tracks.mount(0, kTrack, synth, "test.synth.clap"));
    CHECK_FALSE(tracks.live(0, kTrack));
    CHECK_FALSE(tracks.failed(0, kTrack));
    CHECK(tracks.transientBusy(0, kTrack));
    CHECK(tracks.busyRetries() >= 1u);
    CHECK(tracks.lastError() == "The engine is busy");

    // More than 300 consecutive engine-busy ticks: never permanently latched as failed.
    std::uint32_t now = 0;
    for (int k = 0; k < 350; ++k)
    {
        tracks.setScenes(0, -1);
        tracks.idle(now += 16u);
    }
    CHECK_FALSE(tracks.failed(0, kTrack));
    CHECK(tracks.transientBusy(0, kTrack));
    CHECK(tracks.busyRetries() > 1u);
    CHECK_FALSE(tracks.live(0, kTrack));

    // Drain the queue (engine takes at most 512 messages per block), then allow the
    // bounded backoff (at most 60 frames) to expire: the slot comes up live.
    for (int k = 0; k < 12; ++k)
        rig.block();
    for (int k = 0; k < 150 && ! tracks.live(0, kTrack); ++k)
    {
        tracks.idle(now += 16u);
        tracks.setScenes(0, -1);
        if ((k % 8) == 0)
            rig.block();
    }
    CHECK(tracks.live(0, kTrack));
    CHECK_FALSE(tracks.failed(0, kTrack));
    CHECK_FALSE(tracks.transientBusy(0, kTrack));
    for (int k = 0; k < 4; ++k)
        rig.block();
    rig.bridge->collect();
}

TEST_CASE("c3: PluginFxSlots transient busy backoff never bricks and recovers to live", "[plugin][c3]")
{
    DsoRegistry reg;
    TrackRig rig;
    plugin::host::PluginFxSlots slots(reg, *rig.bridge, 44100.0);

    int filled = 0;
    for (int i = 0; i < 6000; ++i)
    {
        if (! rig.bridge->installRaw(engine::bridge::InstallKind::FxPlugin, 15, 0, nullptr, nullptr))
            break;
        ++filled;
    }
    CHECK(filled > 3000);

    REQUIRE(slots.mount(0, 0, plugintest::effectFixture(), "test.stereo"));
    CHECK_FALSE(slots.live(0, 0));
    CHECK_FALSE(slots.failed(0, 0));
    CHECK(slots.transientBusy(0, 0));
    CHECK(slots.busyRetries() >= 1u);

    std::uint32_t now = 0;
    for (int k = 0; k < 350; ++k)
    {
        slots.setScenes(0, -1);
        slots.idle(now += 16u);
    }
    CHECK_FALSE(slots.failed(0, 0));
    CHECK(slots.transientBusy(0, 0));
    CHECK(slots.busyRetries() > 1u);
    CHECK_FALSE(slots.live(0, 0));

    for (int k = 0; k < 12; ++k)
        rig.block();
    for (int k = 0; k < 150 && ! slots.live(0, 0); ++k)
    {
        slots.idle(now += 16u);
        slots.setScenes(0, -1);
        if ((k % 8) == 0)
            rig.block();
    }
    CHECK(slots.live(0, 0));
    CHECK_FALSE(slots.failed(0, 0));
    CHECK_FALSE(slots.transientBusy(0, 0));
    for (int k = 0; k < 4; ++k)
        rig.block();
    rig.bridge->collect();
}

TEST_CASE("c3: PluginInstrument bypass AllOff fade-out and fade-in parity", "[plugin][c3]")
{
    [[maybe_unused]] const std::size_t rtBefore = base::rt::violationCount();
    DsoRegistry reg;
    plugintest::AudioThread audio;
    auto made = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap", Role::Instrument);
    REQUIRE(made);
    REQUIRE(made.value()->activate(44100.0));
    auto* node = new PluginInstrument(std::move(made.value()));
    auto& fx = plugintest::introspect(node->instance());
    fx.reset();
    fx.releaseFrames = 128;

    engine::BlockContext ctx {};
    ctx.sampleRate = 44100.0;
    ctx.frames = engine::kBlockFrames;
    plugintest::Block onOut;
    const auto on = plugintest::note(NK::On, 0, 60, 127, 1);
    bool wrote = false;

    // Sounding first: full-scale note.
    audio.run([&] {
        node->push(on);
        wrote = node->render(ctx, onOut.l.data(), onOut.r.data());
    });
    REQUIRE(wrote);
    CHECK(onOut.peak() > 0.1f);
    CHECK(fx.noteOns.load() == 1);
    fx.reset();
    fx.releaseFrames = 128;

    // Block 1 under bypass: AllOff (not Choke) plus 1-block 1 -> 0 fade, still runs the fade block.
    node->setBypass(true);
    plugintest::Block fade;
    audio.run([&] { fade.wrote = node->render(ctx, fade.l.data(), fade.r.data()); });
    CHECK(fade.wrote);
    CHECK(fx.chokes.load() == 0); // AllOff, never a hard Choke
    CHECK(fx.noteOffs.load() == 1); // the wildcard release
    CHECK(fx.noteOns.load() == 0); // no new note-ons in the fade block
    {
        const float first = fade.l[0];
        const float mid = fade.l[32];
        const float last = fade.l[63];
        CHECK(std::isfinite(first));
        CHECK(std::isfinite(last));
        CHECK(first > mid);
        CHECK(mid > last);
        CHECK(last < 0.05f); // ramped to (near) silence
        CHECK(fade.peak() > 0.1f); // the tail was audible through the fade
        CHECK(fade.peak() < 0.6f);
    }

    // Block 2 under bypass: fully silent (bypassGain 0, unheard flush only).
    plugintest::Block silent;
    audio.run([&] { silent.wrote = node->render(ctx, silent.l.data(), silent.r.data()); });
    CHECK_FALSE(silent.wrote);
    CHECK(silent.peak() == 0.0f);
    CHECK(fx.chokes.load() == 0);

    // Un-bypass: the next sounding block fades 0 -> 1 cleanly back in.
    node->setBypass(false);
    plugintest::Block back;
    const auto on2 = plugintest::note(NK::On, 0, 62, 127, 2);
    audio.run([&] {
        node->push(on2);
        back.wrote = node->render(ctx, back.l.data(), back.r.data());
    });
    CHECK(back.wrote);
    {
        const float first = back.l[0];
        const float mid = back.l[32];
        const float last = back.l[63];
        CHECK(first < mid);
        CHECK(mid < last);
        CHECK(first < 0.1f); // faded in from silence
        CHECK(last > 0.3f);
    }
    // Steady afterwards: full level, no ramp.
    plugintest::Block steady;
    audio.run([&] { steady.wrote = node->render(ctx, steady.l.data(), steady.r.data()); });
    CHECK(steady.wrote);
    CHECK(steady.l[0] > 0.4f);
    CHECK(steady.peak() > 0.4f);
    CHECK(node->instance().hostThreadViolations() == 0u);
    node->release();
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtBefore);
#endif
}

TEST_CASE("c3: FxProcessor wakes tail-sleeping PLUGIN slot when HostedEffect reports pendingWake (SSOT-07)",
          "[plugin][fx][c3]")
{
    struct PendingWakeStub final : fx::HostedEffect
    {
        bool wake = false;
        int processCalls = 0;

        void process(const fx::ProcessContext&, float* left, float* right) noexcept override
        {
            ++processCalls;
            for (int i = 0; i < base::kBlockFrames; ++i)
            {
                left[i] = 0.0f;
                right[i] = 0.0f;
            }
        }

        void setMix(float) noexcept override {}
        void setBypass(bool) noexcept override {}
        int latencySamples() const noexcept override { return 0; }
        void drop(const fx::ProcessContext&) noexcept override {}
        bool pendingWake() const noexcept override { return wake; }
    };

    fx::FxProcessor proc;
    const auto list = fx::listFor(fx::EffectRegistry::builtin(), fx::SlotKind::Insert);
    proc.build(fx::SlotKind::Insert, list);
    REQUIRE(proc.prepare(44100.0, base::kBlockFrames));

    const int t = fx::typeIndexOf(list, "plugin");
    REQUIRE(t >= 0);
    proc.requestType(t);
    proc.setParam(t, fx::effects::Plugin::kMix, 1.0f);

    PendingWakeStub stub;
    auto* plugin = static_cast<fx::effects::Plugin*>(proc.effect(t));
    REQUIRE(plugin != nullptr);
    plugin->setNode(&stub);

    fx::ProcessContext ctx {};
    ctx.sampleRate = 44100.0;
    ctx.bpm = 120.0;
    ctx.transportRunning = true;
    ctx.triggerOffset.fill(-1);

    std::array<float, base::kBlockFrames> l {};
    std::array<float, base::kBlockFrames> r {};

    // Settle fades / activation and then drain to tail sleep with no pending wake.
    for (int i = 0; i < 4096 && !proc.tailSleeping(); ++i)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        proc.process(l.data(), r.data(), ctx);
    }
    REQUIRE(proc.tailSleeping());
    REQUIRE_FALSE(stub.pendingWake());
    const int callsBeforeWake = stub.processCalls;

    // A queued wake request must wake the slot instead of starving it on silence.
    stub.wake = true;
    l.fill(0.0f);
    r.fill(0.0f);
    proc.process(l.data(), r.data(), ctx);

    CHECK(stub.processCalls > callsBeforeWake);
    CHECK_FALSE(proc.tailSleeping());
}
