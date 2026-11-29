// The CLAP instance's processing lifecycle (plan §10.2): stop_processing when the plug-in may sleep (each process
// status, the tail extension, note-end events), waking on notes and edits, latency queried at activation and a
// latency change restarting an active plug-in, request_restart (the detach handshake with a fade out / fade in), the
// registry's one load and init per binary, and two hosts (live + offline render) running instances of one binary at
// the same time.
#include "PluginTestUtil.h"
#include "plugin/clap/DsoRegistry.h"

#include <clap/ext/latency.h>

#include <catch_amalgamated.hpp>

#include <thread>
#include <vector>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using plugintest::AudioThread;
using plugintest::Block;
using NK = engine::notes::NoteKind;

namespace
{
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
    }
    void activate() { REQUIRE(inst->activate(44100.0)); }
    // One block with `events`; returns whether the plug-in wrote audio.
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
    int blocksUntilAsleep(int limit)
    {
        for (int k = 1; k <= limit; ++k)
        {
            block();
            if (! inst->processingNow())
                return k;
        }
        return -1;
    }
};
} // namespace

TEST_CASE("clap: stop_processing when the plug-in may sleep", "[plugin][clap][tail]")
{
    const auto on = plugintest::note(NK::On, 0, 60, 127, 1);
    const auto off = plugintest::note(NK::Off, 0, 60, 0, 1);

    SECTION("CONTINUE_IF_NOT_QUIET: after the first quiet block with no note held")
    {
        Rig rig("test.synth.clap", 1);
        rig.activate();
        rig.fx->releaseFrames = 100; // 1.6 blocks of release
        CHECK_FALSE(rig.block());    // nothing to do: not even started
        CHECK(rig.fx->starts == 0);
        REQUIRE(rig.block({on}));
        CHECK(rig.inst->sounding());
        rig.block({off});
        CHECK(rig.inst->processingNow());
        rig.block(); // the release ends in this block (frame 36): not quiet yet
        CHECK(rig.inst->processingNow());
        rig.block(); // quiet
        CHECK_FALSE(rig.inst->processingNow());
        CHECK_FALSE(rig.inst->sounding());
        CHECK(rig.fx->stops == 1);
        CHECK_FALSE(rig.block()); // asleep: no process call
        const int processes = rig.fx->processes;
        rig.block();
        CHECK(rig.fx->processes == processes);
        REQUIRE(rig.block({on})); // a note wakes it
        CHECK(rig.fx->starts == 2);
        CHECK(rig.fx->wrongThread == 0);
    }
    SECTION("TAIL: the tail extension's frames of quiet")
    {
        Rig rig("test.synth.clap", 2);
        rig.fx->tail = 640; // 10 blocks
        rig.fx->releaseFrames = 0;
        rig.activate();
        rig.block({on});
        rig.block({off});
        CHECK(rig.blocksUntilAsleep(100) == 9); // the note-off block is the first quiet one (no release)
    }
    SECTION("SLEEP: at once (once no note is held)")
    {
        Rig rig("test.synth.clap", 3);
        rig.fx->releaseFrames = 0;
        rig.activate();
        rig.block({on});
        rig.block();
        CHECK(rig.inst->processingNow()); // a note is held
        rig.block({off});
        CHECK_FALSE(rig.inst->processingNow());
    }
    SECTION("CONTINUE: the note-end of every voice, else 5 s of quiet")
    {
        Rig rig("test.synth.clap", 0);
        rig.fx->releaseFrames = 10;
        rig.activate();
        rig.block({on});
        rig.block({off}); // the release and its NOTE_END in this block
        CHECK(rig.inst->processingNow());
        rig.block(); // the first quiet block: every voice ended
        CHECK_FALSE(rig.inst->processingNow());

        rig.fx->sendNoteEnd = false;
        rig.block({on});
        rig.block({off});
        CHECK(rig.blocksUntilAsleep(Instance::kIdleBlocks + 10) == Instance::kIdleBlocks);
    }
    SECTION("an edit wakes a sleeping plug-in for one block")
    {
        Rig rig("test.synth.clap", 1);
        rig.activate();
        REQUIRE(rig.inst->setValue(1, 0.5));
        rig.block();
        CHECK(rig.fx->paramValues == 1);
        CHECK(rig.fx->stops == 1); // quiet: back to sleep at once
    }
}

TEST_CASE("clap: latency at activation; a change restarts the active plug-in", "[plugin][clap][latency][restart]")
{
    Rig rig;
    rig.fx->latency = 32;
    rig.activate();
    CHECK(rig.inst->latency() == 32);
    const auto on = plugintest::note(NK::On, 0, 60, 127, 1);
    REQUIRE(rig.block({on}));

    rig.fx->latency = 48;
    const auto* hostLatency =
        static_cast<const clap_host_latency_t*>(rig.inst->host()->get_extension(rig.inst->host(), CLAP_EXT_LATENCY));
    hostLatency->changed(rig.inst->host());
    rig.inst->idle(0); // asks the audio side to let go
    CHECK(rig.inst->restartPending());
    REQUIRE(rig.block()); // the last block fades out, then stop_processing on the audio thread
    CHECK(rig.out.l[0] > 0.45f);
    CHECK(rig.out.l[63] == 0.0f);
    CHECK(rig.fx->stops == 1);
    rig.inst->idle(1); // deactivate, re-query, activate
    CHECK_FALSE(rig.inst->restartPending());
    CHECK(rig.inst->restarts() == 1);
    CHECK(rig.inst->latency() == 48);
    CHECK(rig.fx->deactivates == 1);
    CHECK(rig.fx->activates == 2);
    CHECK(rig.fx->wrongThread == 0);
    CHECK(rig.inst->hostThreadViolations() == 0);
}

TEST_CASE("clap: request_restart detaches, re-activates and fades back in", "[plugin][clap][restart]")
{
    Rig rig;
    rig.activate();
    const auto on = plugintest::note(NK::On, 0, 60, 127, 1);
    REQUIRE(rig.block({on}));
    REQUIRE(rig.inst->setValue(2, 1.0)); // the fixture calls request_restart from process()
    REQUIRE(rig.block());
    rig.inst->idle(0);
    CHECK(rig.inst->restartPending());
    REQUIRE(rig.block()); // fade out + stop
    CHECK(rig.out.l[63] == 0.0f);
    rig.inst->idle(1);
    CHECK(rig.inst->restarts() == 1);
    CHECK(rig.fx->activates == 2);

    // While the restart re-activates, notes are not lost afterwards: the next note wakes it and fades in.
    REQUIRE(rig.inst->setValue(2, 0.0));
    REQUIRE(rig.block({on}));
    CHECK(rig.out.l[0] < 0.05f); // the first block after a restart fades in
    CHECK(rig.out.l[63] == 0.5f);
    REQUIRE(rig.block());
    CHECK(rig.out.l[0] == 0.5f);

    SECTION("an instance the audio thread does not use restarts at once")
    {
        Rig idle;
        idle.activate();
        idle.inst->requestRestart();
        idle.inst->idle(0);
        CHECK(idle.inst->restarts() == 1);
        CHECK(idle.fx->starts == 0);
    }
}

TEST_CASE("clap: detach lets the audio thread stop processing before an unmount", "[plugin][clap][threads]")
{
    Rig rig;
    rig.activate();
    REQUIRE(rig.block({plugintest::note(NK::On, 0, 60, 127, 1)}));
    CHECK_FALSE(rig.inst->detach());
    rig.block();
    CHECK(rig.inst->detach());
    CHECK(rig.fx->stops == 1);
    CHECK_FALSE(rig.block({plugintest::note(NK::On, 0, 62, 127, 2)})); // detached: dropped
    rig.inst->attach();
    REQUIRE(rig.block({plugintest::note(NK::On, 0, 62, 127, 3)}));
    CHECK_FALSE(rig.inst->detach());
    rig.block();
    REQUIRE(rig.inst->detach());
    rig.inst.reset();
    CHECK(rig.fx->wrongThread == 0); // every stop_processing ran on the audio thread
}

TEST_CASE("clap: one load and init per binary; live and offline hosts run instances side by side",
          "[plugin][clap][registry][concurrency]")
{
    DsoRegistry reg;
    std::vector<std::unique_ptr<Instance>> keep;
    for (const char* id : {"test.synth.clap", "test.synth.midi", "test.synth.clap"})
    {
        auto r = Instance::create(reg, plugintest::behaviourFixture(), id, Role::Instrument);
        REQUIRE(r);
        keep.push_back(std::move(r.value()));
    }
    const int* inits = static_cast<const int*>(keep.front()->dso().factory("org.freesp16.test.init-count"));
    REQUIRE(inits != nullptr);
    CHECK(*inits == 1);
    CHECK(reg.loaded() == 1);
    keep.clear();
    auto missing = Instance::create(reg, plugintest::fixture("no-such.clap"), "", Role::Instrument);
    CHECK_FALSE(missing);
    auto wrongId = Instance::create(reg, plugintest::behaviourFixture(), "test.nothing", Role::Instrument);
    CHECK_FALSE(wrongId);

    // Two threads, each the main and the audio thread of its own instances (the offline render worker and the live
    // host), create, play and destroy instances of the same binary at once: init and create are serialised by the
    // registry, the outputs are identical.
    std::vector<float> sums(2, 0.0f);
    std::vector<std::uint64_t> violations(2, 0);
    auto worker = [&](int w) {
        for (int round = 0; round < 20; ++round)
        {
            auto r = Instance::create(reg, plugintest::behaviourFixture(), "test.synth.both", Role::Instrument);
            if (! r || ! r.value()->activate(44100.0))
                return;
            auto& inst = *r.value();
            Block out;
            engine::BlockContext ctx;
            {
                base::rt::ScopedRealtimeThread rt; // the same thread is "audio" for process()
                for (int k = 0; k < 8; ++k)
                {
                    if (k == 0)
                        inst.pushNote(plugintest::note(NK::On, 5, 60, 100, 1));
                    if (inst.process(ctx, nullptr, nullptr, out.l.data(), out.r.data()))
                        for (float v : out.l)
                            sums[static_cast<std::size_t>(w)] += v;
                }
            }
            violations[static_cast<std::size_t>(w)] += inst.hostThreadViolations();
        }
    };
    std::thread a(worker, 0), b(worker, 1);
    a.join();
    b.join();
    CHECK(sums[0] > 0.0f);
    CHECK(sums[0] == sums[1]);
    CHECK(violations[0] == 0);
    CHECK(violations[1] == 0);
    CHECK(reg.loaded() == 1);
}
